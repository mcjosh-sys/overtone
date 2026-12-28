/*
 * Parses state.conf files with the engine's own parser and prints what each
 * class ends up with. Used by tests/module/run.sh to check compiled profiles.
 *   parse_check FILE...
 */
#include <stdio.h>
#include <stdlib.h>

#include "overtone.h"

int main(int argc, char **argv) {
    int bad = 0;
    for (int a = 1; a < argc; a++) {
        static char buf[65536];
        FILE *f = fopen(argv[a], "r");
        if (f == NULL) { perror(argv[a]); return 2; }
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = '\0';
        ot_config c;
        char err[128];
        if (ot_config_parse(buf, &c, err, sizeof(err)) != 0) {
            printf("%s: %s\n", argv[a], err);
            bad = 1;
            continue;
        }
        printf("%s: enabled=%d\n", argv[a], c.enabled);
        for (int i = 0; i < OT_CLASS_COUNT; i++) {
            const ot_settings *s = &c.cls[i];
            int bands = 0;
            for (int b = 0; b < OT_EQ_BANDS; b++) bands += s->eq[b].type != OT_BAND_OFF;
            printf("  %s profile=%s bypass=%d preamp=%.1f auto=%d hpf=%.0f bands=%d bass=%d/%.0f/%.1f "
                   "vb=%.0f/%.2f width=%.2f xfeed=%d vz=%d loud=%.2f lim=%d/%.1f\n",
                   ot_class_name(i), s->profile, s->bypass, s->preamp_db, s->auto_preamp, s->hpf_hz,
                   bands, s->bass_mode, s->bass_freq, s->bass_gain, s->vb_cutoff, s->vb_amount, s->width,
                   s->crossfeed, s->virtualizer, s->loudness, s->limiter_on, s->limiter_db);
        }
    }
    return bad;
}
