// test_string_model.c -- the Plucked String oscillator's model on its own (string_model.c only):
// tuning across the keyboard, decay and release times, the harmonic-node touch, and stability of
// every exciter at extreme settings. Pass/fail checks only (no golden hashes): the full-engine
// renders of the same oscillator are fingerprinted by test_clap_patches.
#include "core/string_model.h"
#include "test_common.h"

static HdsStringPool g_pool;
static int g_leg = 0;
#define N_MAX (48000 * 3)
static float g_buf[N_MAX];

static void render(const StringModelParams *sp, double hz, int n, int release_at, int velocity) {
    int slot = -1; bool trig = true;
    for (int i = 0; i < n; i++) {
        float l, r;
        g_buf[i] = hds_string_render(&g_pool, &slot, &trig, &g_leg, sp, (float)hz, 0.0f, i >= release_at, velocity, 0.0f, 1.0f, -1.0f, &l, &r);
    }
    hds_string_release(&g_pool, &slot);
}

// Magnitude of frequency f over g_buf[from, from+n) (Hann window).
static double mag_at(int from, int n, double f) {
    double re = 0, im = 0;
    for (int i = 0; i < n; i++) {
        double w = 0.5 - 0.5 * cos(2 * M_PI * i / (n - 1));
        re += w * g_buf[from + i] * cos(2 * M_PI * f * i / 48000.0);
        im += w * g_buf[from + i] * sin(2 * M_PI * f * i / 48000.0);
    }
    return sqrt(re * re + im * im);
}
// Strongest frequency within +-3% of `near` (0.05% steps, then a finer pass).
static double peak_freq(int from, int n, double near) {
    double best = 0, bf = near;
    for (double f = near * 0.97; f <= near * 1.03; f += near * 0.0005) { double m = mag_at(from, n, f); if (m > best) { best = m; bf = f; } }
    double c = bf;
    for (double f = c - near * 0.0005; f <= c + near * 0.0005; f += near * 0.00002) { double m = mag_at(from, n, f); if (m > best) { best = m; bf = f; } }
    return bf;
}
static double rms(int from, int n) { double s = 0; for (int i = from; i < from + n; i++) s += (double)g_buf[i] * g_buf[i]; return sqrt(s / n); }

static StringModelParams plain(void) {
    StringModelParams sp; hds_string_default_params(&sp);
    sp.pol_detune = sp.pol_coupling = sp.pol_width = 0; sp.nonlinear = 0; sp.body = 0; sp.stiffness = 0;
    return sp;
}

int main(void) {
    // 1. Tuning: the fundamental within 1 cent from E1 to E7, at default damping and at high damping.
    float dampings[2] = { 40.0f, 90.0f };
    for (int d = 0; d < 2; d++) {
        StringModelParams sp = plain(); sp.damping = dampings[d];
        double worst = 0; int worst_key = 0;
        for (int key = 28; key <= 100; key += 6) {
            double hz = 440.0 * pow(2.0, (key - 69) / 12.0);
            render(&sp, hz, 48000, N_MAX, 100);
            double c = 1200.0 * log2(peak_freq(4800, 24000, hz) / hz);
            if (fabs(c) > fabs(worst)) { worst = c; worst_key = key; }
        }
        char name[64]; snprintf(name, sizeof name, "string_model/tuning/damping_%d", (int)dampings[d]);
        test_check(fabs(worst) < 1.0, name, "worst fundamental error %+.2f cents (MIDI %d)", worst, worst_key);
    }

    // 2. Decay: with key tracking off, the level falls 60 dB in about Decay seconds (within 25%).
    {
        StringModelParams sp = plain(); sp.decay = 1.5f; sp.decay_keytrack = 0;
        render(&sp, 261.63, N_MAX, N_MAX, 100);
        double a = rms(4800, 4800), b = rms(4800 + 48000, 4800);
        double t60 = 60.0 / (20.0 * log10(a / b));
        test_check(t60 > 1.5 * 0.75 && t60 < 1.5 * 1.25, "string_model/decay_time", "measured T60 %.2f s for Decay 1.5 s", t60);
    }
    // 3. Release: once released, it dies far faster than while held.
    {
        StringModelParams sp = plain(); sp.decay = 8.0f; sp.release = 0.2f;
        render(&sp, 196.0, 48000, 9600, 100);
        double held = rms(4800, 2400), later = rms(9600 + 19200, 2400); // 0.4 s after release
        test_check(later < held * 0.02, "string_model/release_damps", "0.4 s after release the level is %.1f%% of the held level (Release 0.2 s)", 100.0 * later / held);
    }
    // 4. Harmonic node at 1/2: the fundamental (and odd partials) are damped, the 2nd partial rings.
    {
        StringModelParams sp = plain(); sp.decay = 6.0f;
        render(&sp, 146.83, 48000, N_MAX, 100);
        double free_ratio = mag_at(9600, 24000, 146.83) / mag_at(9600, 24000, 293.66);
        sp.harmonic_node = 2; sp.harmonic_amt = 80;
        render(&sp, 146.83, 48000, N_MAX, 100);
        double touched_ratio = mag_at(9600, 24000, 146.83) / mag_at(9600, 24000, 293.66);
        test_check(touched_ratio < free_ratio * 0.1, "string_model/harmonic_node", "fundamental/2nd ratio %.3f touched vs %.3f free", touched_ratio, free_ratio);
    }
    // 5a. Mute: Mute 100 cuts a ringing low note's decay to under half a second, and moving the
    //     mute while notes sound (on and off every 125 ms, as a pedal or wheel might) never makes
    //     a step bigger than the open note's own waveform does. Magnetic pickups, two of them.
    {
        StringModelParams sp; hds_string_default_params(&sp);
        sp.body = 0; sp.decay = 9; sp.pickup_type = 1; sp.pickup_mix = 50; sp.pickup_pos = 8; sp.pickup2_pos = 22;
        int slot = -1; bool trig = true;
        for (int i = 0; i < N_MAX; i++) { float l, r; g_buf[i] = hds_string_render(&g_pool, &slot, &trig, &g_leg, &sp, 55.0f, 0.0f, false, 100, 0.0f, 1.0f, -1.0f, &l, &r); }
        hds_string_release(&g_pool, &slot);
        double open_t60 = 60.0 / (20.0 * log10(rms(9600, 2400) / rms(72000, 2400)) / 1.3);
        sp.mute = 100; slot = -1; trig = true;
        for (int i = 0; i < N_MAX; i++) { float l, r; g_buf[i] = hds_string_render(&g_pool, &slot, &trig, &g_leg, &sp, 55.0f, 0.0f, false, 100, 0.0f, 1.0f, -1.0f, &l, &r); }
        hds_string_release(&g_pool, &slot);
        double muted_t60 = 60.0 / (20.0 * log10(rms(2400, 2400) / rms(9600, 2400)) / 0.15);
        test_check(muted_t60 < 0.5 && open_t60 > 5.0, "string_model/mute_decay", "T60 open %.2f s, Mute 100 %.3f s", open_t60, muted_t60);

        sp.mute = 0; double steps[2];
        for (int pass = 0; pass < 2; pass++) {
            slot = -1; trig = true; double mx = 0; float prev = 0;
            for (int i = 0; i < 72000; i++) {
                float l, r, ext = (pass && ((i / 6000) & 1)) ? 1.0f : 0.0f;
                float y = hds_string_render(&g_pool, &slot, &trig, &g_leg, &sp, 82.41f, 0.0f, false, 100, ext, 1.0f, -1.0f, &l, &r);
                if (i > 4800 && fabsf(y - prev) > mx) mx = fabsf(y - prev);
                prev = y;
            }
            hds_string_release(&g_pool, &slot);
            steps[pass] = mx;
        }
        test_check(steps[1] <= steps[0] * 1.1, "string_model/mute_no_clicks", "largest step %.4f with the mute moving vs %.4f open", steps[1], steps[0]);
    }
    // 5b. String material: a flatwound loses its highs much faster than a roundwound, and a dead
    //     (Age 100) roundwound sustains for less time than a new one.
    {
        double hl[2], t60[2];
        for (int k = 0; k < 2; k++) {
            StringModelParams sp; hds_string_default_params(&sp);
            sp.body = 0; sp.decay = 9; sp.pickup_type = 1;
            if (k) sp.string_type = STRING_TYPE_FLAT;
            render(&sp, 55.0, N_MAX, N_MAX, 100);
            double lo = 0, hi = 0;
            for (int n = 1; n <= 4; n++) lo += mag_at(24000, 4800, n * 55.0);
            for (int n = 8; n <= 16; n++) hi += mag_at(24000, 4800, n * 55.0);
            hl[k] = hi / lo;
        }
        for (int k = 0; k < 2; k++) {
            StringModelParams sp; hds_string_default_params(&sp); sp.body = 0; sp.decay = 9; sp.string_age = k ? 100.0f : 0.0f;
            render(&sp, 55.0, N_MAX, N_MAX, 100);
            t60[k] = 60.0 / (20.0 * log10(rms(9600, 4800) / rms(96000, 4800)) / 1.8);
        }
        test_check(hl[1] < hl[0] * 0.4 && t60[1] < t60[0] * 0.8, "string_model/string_types",
                   "highs/lows at 0.5 s: flat %.4f vs round %.4f; T60 old %.2f s vs new %.2f s", hl[1], hl[0], t60[1], t60[0]);
    }
    // 5c. Hammer-on: the pitch changes at once (within 10 ms) without restarting the note, and a
    //     pull-off back down does the same.
    {
        StringModelParams sp; hds_string_default_params(&sp); sp.body = 0; sp.decay = 9; sp.nonlinear = 0;
        int slot = -1; bool trig = true;
        for (int i = 0; i < N_MAX; i++) {
            float l, r; double hz = (i >= 24000 && i < 72000) ? 98.0 : 82.41;
            if (i == 24000) g_leg = 1; else if (i == 72000) g_leg = 2;
            g_buf[i] = hds_string_render(&g_pool, &slot, &trig, &g_leg, &sp, (float)hz, 0.0f, false, 100, 0.0f, 1.0f, -1.0f, &l, &r);
        }
        hds_string_release(&g_pool, &slot);
        double up = 1200.0 * log2(peak_freq(24480, 9600, 98.0) / 98.0), down = 1200.0 * log2(peak_freq(72480, 9600, 82.41) / 82.41);
        double before = rms(21600, 2400), after = rms(24240, 2400);
        test_check(fabs(up) < 5.0 && fabs(down) < 5.0 && after > 0.4 * before, "string_model/hammer_on",
                   "pitch after hammer-on %+.1f c, after pull-off %+.1f c; level %.3f -> %.3f", up, down, before, after);
    }
    // 5d. Slap and pop: a slap's first 40 ms are far brighter than a pluck's (click and fret
    //     rattle) and the rattle has died away by 150 ms; both stay well inside the safety limit
    //     through magnetic pickups.
    {
        double early[3], late[3]; float peak[3];
        int exc[3] = { STRING_EXC_PLUCK, STRING_EXC_SLAP, STRING_EXC_POP };
        for (int k = 0; k < 3; k++) {
            StringModelParams sp; hds_string_default_params(&sp);
            sp.body = 0; sp.decay = 9; sp.pickup_type = 1; sp.pickup_mix = 50; sp.pickup_pos = 8; sp.pickup2_pos = 22; sp.exciter = (float)exc[k];
            render(&sp, 55.0, 48000, N_MAX, 110);
            double lo = 0, hi = 0, lo2 = 0, hi2 = 0;
            for (double f = 30; f < 500; f *= 1.05) { lo += mag_at(0, 1920, f); lo2 += mag_at(7200, 1920, f); }
            for (double f = 2000; f < 8000; f *= 1.05) { hi += mag_at(0, 1920, f); hi2 += mag_at(7200, 1920, f); }
            early[k] = hi / lo; late[k] = hi2 / lo2;
            peak[k] = 0; for (int i = 0; i < 48000; i++) if (fabsf(g_buf[i]) > peak[k]) peak[k] = fabsf(g_buf[i]);
        }
        test_check(early[1] > 10.0 * early[0] && late[1] < early[1] * 0.2 && peak[1] < 2.5f && peak[2] < 2.5f, "string_model/slap_pop",
                   "highs share: pluck %.4f, slap %.4f -> %.4f at 150 ms; peaks pluck %.2f slap %.2f pop %.2f", early[0], early[1], late[1], peak[0], peak[1], peak[2]);
    }
    // 5e. String choice: the same note (A2) played high up the thickest string of a 4-string bass
    //     is darker than on the thinnest string near the nut (3rd harmonic well down).
    {
        StringModelParams sp; hds_string_default_params(&sp);
        sp.body = 0; sp.decay = 9; sp.pickup_type = 1; sp.pickup_mix = 50; sp.pickup_pos = 8; sp.pickup2_pos = 22; sp.string_set = STRING_SET_BASS4;
        double h3[2]; float lf[2] = { 0.891f, 0.375f }, gg[2] = { 0.0f, 1.0f };
        for (int k = 0; k < 2; k++) {
            int slot = -1; bool trig = true;
            for (int i = 0; i < 48000; i++) { float l, r; g_buf[i] = hds_string_render(&g_pool, &slot, &trig, &g_leg, &sp, 110.0f, 0.0f, false, 100, 0.0f, lf[k], gg[k], &l, &r); }
            hds_string_release(&g_pool, &slot);
            h3[k] = 20.0 * log10(mag_at(4800, 9600, 330.0) / mag_at(4800, 9600, 110.0));
        }
        test_check(h3[1] < h3[0] - 10.0, "string_model/string_choice", "3rd harmonic vs fundamental: G string fret 2 %.1f dB, E string fret 17 %.1f dB", h3[0], h3[1]);
    }
    // 5. No built-in tremolo: at default settings the amplitude envelope (10 ms RMS, decay trend
    //    removed) never swings more than +-1.5 dB at any rate from 0.2 to 20 Hz, on any of four
    //    notes. (The second polarization's coupling once did +-6-7 dB at a rate that rose with
    //    pitch.)
    {
        const double notes[] = { 65.41, 110.0, 220.0, 440.0 };
        double worst = 0, worst_rate = 0, worst_note = 0;
        for (int k = 0; k < 4; k++) {
            StringModelParams sp; hds_string_default_params(&sp);
            render(&sp, notes[k], N_MAX, N_MAX, 100);
            int W = 480, M = N_MAX / W, a = 20; double env[300], sx = 0, sy = 0, sxx = 0, sxy = 0; int n = 0;
            for (int m = 0; m < M; m++) { double e = rms(m * W, W); env[m] = 20 * log10(e + 1e-12); }
            for (int m = a; m < M; m++, n++) { sx += m; sy += env[m]; sxx += (double)m * m; sxy += m * env[m]; }
            double sl = (n * sxy - sx * sy) / (n * sxx - sx * sx), ic = (sy - sl * sx) / n;
            for (double f = 0.2; f <= 20.0; f += 0.05) {
                double re = 0, im = 0;
                for (int m = a; m < M; m++) { double r = env[m] - (ic + sl * m); re += r * cos(2 * M_PI * f * m * 0.01); im += r * sin(2 * M_PI * f * m * 0.01); }
                double amp = 2 * sqrt(re * re + im * im) / (M - a);
                if (amp > worst) { worst = amp; worst_rate = f; worst_note = notes[k]; }
            }
        }
        test_check(worst < 1.5, "string_model/no_tremolo", "amplitude swings +-%.2f dB at %.2f Hz on the %.0f Hz note", worst, worst_rate, worst_note);
    }
    // 6. Every exciter, every control at its minimum and its maximum, lowest/middle/highest
    //    notes: always finite and bounded.
    {
        const size_t offs[] = { offsetof(StringModelParams, exc_hardness), offsetof(StringModelParams, exc_bright), offsetof(StringModelParams, exc_vel_bright),
            offsetof(StringModelParams, exc_noise), offsetof(StringModelParams, exc_input), offsetof(StringModelParams, bow_pressure), offsetof(StringModelParams, bow_speed),
            offsetof(StringModelParams, pluck_pos), offsetof(StringModelParams, pickup_pos), offsetof(StringModelParams, decay), offsetof(StringModelParams, damping),
            offsetof(StringModelParams, decay_keytrack), offsetof(StringModelParams, release), offsetof(StringModelParams, stiffness), offsetof(StringModelParams, nonlinear),
            offsetof(StringModelParams, harmonic_node), offsetof(StringModelParams, harmonic_amt), offsetof(StringModelParams, buzz), offsetof(StringModelParams, pol_detune),
            offsetof(StringModelParams, pol_coupling), offsetof(StringModelParams, pol_width), offsetof(StringModelParams, body), offsetof(StringModelParams, body_size),
            offsetof(StringModelParams, pickup_type), offsetof(StringModelParams, pickup2_pos), offsetof(StringModelParams, pickup_mix),
            offsetof(StringModelParams, pickup_res), offsetof(StringModelParams, pickup_q), offsetof(StringModelParams, mute),
            offsetof(StringModelParams, string_type), offsetof(StringModelParams, string_age), offsetof(StringModelParams, legato_amt) };
        const float lo[] = {0,0,0,0,0,0,0,1,1,0.05f,0,0,0.01f,0,0,0,0,0,0,0,0,0,0, 0,1,0,500,0,0, 0,0,0},
                    hi[] = {100,100,100,100,100,100,100,50,50,30,100,100,10,100,100,9,100,100,20,100,100,100,100, 1,50,100,8000,100,100, 3,100,100};
        const double notes[] = { 27.5, 261.63, 4186.0 };
        int bad = 0; float peak = 0;
        for (int ex = 0; ex < STRING_EXC_COUNT; ex++) for (int extreme = 0; extreme < 2; extreme++) for (int k = 0; k < 3; k++) {
            StringModelParams sp; hds_string_default_params(&sp); sp.exciter = (float)ex;
            for (size_t i = 0; i < sizeof offs / sizeof offs[0]; i++) *(float *)((char *)&sp + offs[i]) = extreme ? hi[i] : lo[i];
            render(&sp, notes[k], 48000, 36000, 127);
            for (int i = 0; i < 48000; i++) { if (!isfinite(g_buf[i])) bad++; else if (fabsf(g_buf[i]) > peak) peak = fabsf(g_buf[i]); }
        }
        test_check(bad == 0 && peak < 4.0f, "string_model/stable_at_extremes", "%d non-finite samples, peak %.3f", bad, peak);
    }
    return test_exit_code();
}
