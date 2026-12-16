/* The boot window of a resumed game (GammaOS).
 *
 * A game resumed at boot runs while Android is still starting: for the first twenty seconds or
 * so it shares the processor with every boot service. This records how the game ran in that
 * time: the interval between the frames it showed, from its first frame until ten seconds
 * after Android reports the boot complete, and prints one line with the frame count, the
 * average rate, the 50th, 95th, 99th percentile and the longest interval, and how many
 * intervals were longer than one and a half refreshes. A game started after the boot records
 * nothing.
 *
 * One header, C and C++, no allocation: the caller reports each shown frame from its
 * presenting thread (nano_boot_window_frame) and that is all. The window's end is looked up
 * every 32 frames. NANO_BOOT_WINDOW_LOG(text) must be defined by the including file. */
#ifndef GAMMAOS_NANO_BOOT_WINDOW_H
#define GAMMAOS_NANO_BOOT_WINDOW_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>

#define NANO_BOOT_WINDOW_MAX     8192                    /* over two minutes of 60 Hz frames */
#define NANO_BOOT_WINDOW_SETTLE  10000000000LL           /* ten seconds after the boot is complete */

typedef struct
{
   int      state;            /* 0 not started, 1 recording, 2 reported or not a boot session */
   int      count;
   int64_t  first_ns, last_ns, complete_ns;
   uint32_t us[NANO_BOOT_WINDOW_MAX];
} nano_boot_window_t;

static nano_boot_window_t nano_boot_window_state;

static inline int64_t nano_boot_window_now(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_BOOTTIME, &ts);
   return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static inline int nano_boot_window_complete(void)
{
   char v[PROP_VALUE_MAX] = {0};
   return __system_property_get("sys.boot_completed", v) > 0 && v[0] == '1';
}

static int nano_boot_window_cmp(const void *a, const void *b)
{
   const uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;
   return x < y ? -1 : x > y;
}

/* The window is still open (the boot priority of the game's threads follows it). */
static inline int nano_boot_window_open(void)
{
   return nano_boot_window_state.state == 1;
}

/* refresh_hz: the panel's. underruns: asked once, when the window closes, for the audio
 * stream's count of underruns (NULL when there is none to ask). Returns 1 once, when the
 * window has just closed and the line was printed. */
static inline int nano_boot_window_frame(float refresh_hz, int (*underruns)(void))
{
   nano_boot_window_t *w = &nano_boot_window_state;
   const int64_t now     = nano_boot_window_now();
   if (w->state == 2)
      return 0;
   if (w->state == 0)
   {
      if (nano_boot_window_complete())
      {
         w->state = 2;
         return 0;
      }
      w->state    = 1;
      w->first_ns = w->last_ns = now;
      return 0;
   }
   if (w->count < NANO_BOOT_WINDOW_MAX)
      w->us[w->count++] = (uint32_t)((now - w->last_ns) / 1000);
   w->last_ns = now;
   if ((w->count & 31) != 0 && w->count < NANO_BOOT_WINDOW_MAX)
      return 0;
   if (!w->complete_ns && nano_boot_window_complete())
      w->complete_ns = now;
   if ((w->complete_ns && now - w->complete_ns >= NANO_BOOT_WINDOW_SETTLE)
         || w->count >= NANO_BOOT_WINDOW_MAX)
   {
      char line[320];
      const double period_us = 1e6 / (refresh_hz > 1.0f ? refresh_hz : 60.0f);
      const double secs      = (double)(w->last_ns - w->first_ns) / 1e9;
      int late = 0, i;
      for (i = 0; i < w->count; i++)
         if (w->us[i] > period_us * 1.5)
            late++;
      qsort(w->us, (size_t)w->count, sizeof(w->us[0]), nano_boot_window_cmp);
      snprintf(line, sizeof(line),
            "boot window: %d frames in %.1f s (%.2f fps) from %.3f s after boot, boot complete at "
            "%.3f s; frame interval p50 %.2f ms, p95 %.2f ms, p99 %.2f ms, longest %.1f ms; "
            "%d longer than 1.5 refreshes; audio underruns %d",
            w->count, secs, secs > 0.0 ? w->count / secs : 0.0, (double)w->first_ns / 1e9,
            (double)w->complete_ns / 1e9,
            w->count ? w->us[w->count / 2] / 1000.0 : 0.0,
            w->count ? w->us[(int)(w->count * 0.95)] / 1000.0 : 0.0,
            w->count ? w->us[(int)(w->count * 0.99)] / 1000.0 : 0.0,
            w->count ? w->us[w->count - 1] / 1000.0 : 0.0, late, underruns ? underruns() : -1);
      NANO_BOOT_WINDOW_LOG(line);
      w->state = 2;
      return 1;
   }
   return 0;
}

#endif
