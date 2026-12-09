/* SPDX-License-Identifier: GPL-3.0-only
 * HORATIO-1 host-side Plaits audio smoke test.
 * Exercises the same fixed-memory adapter used by the FM-1 target. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "horatio_plaits.h"

int main(void) {
    int16_t samples[1024];
    uint32_t model;
    uint32_t silent = 0;

    horatio_plaits_init();

    for (model = 0; model < HORATIO_PLAITS_MODELS; ++model) {
        uint32_t i;
        int32_t peak = 0;
        uint64_t energy = 0;

        /* Let the previous model's delayed trigger return fully low. */
        horatio_plaits_all_off(0);
        horatio_plaits_render(0, samples, 48);

        horatio_plaits_configure(0, model, 60 * 128,
                                 19660, 16384, 19660,
                                 24575, 16384, 0, 32767, 1);
        horatio_plaits_note_on(0);
        horatio_plaits_render(0, samples, 1024);

        for (i = 0; i < 1024; ++i) {
            int32_t value = samples[i];
            int32_t magnitude = value < 0 ? -value : value;
            if (magnitude > peak) peak = magnitude;
            energy += (uint64_t)(magnitude * magnitude);
        }

        printf("Plaits model %u: peak=%ld energy=%llu\n",
               (unsigned)model, (long)peak,
               (unsigned long long)energy);
        if (peak < 2 || energy < 1024u) {
            fprintf(stderr, "Plaits model %u produced no meaningful audio\n",
                    (unsigned)model);
            ++silent;
        }
    }


    /* The Rochefsky recipes marked "trigger: no" must also render when
     * Plaits' trigger input is explicitly left unpatched. Cover each model
     * used by those recipes, not just the ordinary patched-trigger path. */
    {
        static const uint8_t unpatched_models[] = {12u, 14u, 5u, 11u, 9u};
        uint32_t m;
        for (m = 0; m < sizeof(unpatched_models); ++m) {
            uint32_t i;
            int32_t peak = 0;
            uint64_t energy = 0;
            horatio_plaits_all_off(0);
            horatio_plaits_render(0, samples, 48);
            horatio_plaits_configure(0, unpatched_models[m], 60 * 128,
                                     16384, 16384, 16384,
                                     24575, 16384, 0, 32767, 0);
            horatio_plaits_note_on(0);
            horatio_plaits_render(0, samples, 1024);
            for (i = 0; i < 1024; ++i) {
                int32_t value = samples[i];
                int32_t magnitude = value < 0 ? -value : value;
                if (magnitude > peak) peak = magnitude;
                energy += (uint64_t)(magnitude * magnitude);
            }
            if (peak < 2 || energy < 1024u) {
                fprintf(stderr,
                        "Unpatched-trigger Plaits model %u produced no meaningful audio\\n",
                        (unsigned)unpatched_models[m]);
                ++silent;
            }
        }
    }


    if (silent) {
        fprintf(stderr, "%u of %u Plaits models failed audio smoke test\n",
                (unsigned)silent, (unsigned)HORATIO_PLAITS_MODELS);
        return 1;
    }
    puts("HORATIO-1 Plaits audio smoke test passed: all 20 retained models rendered.");
    return 0;
}
