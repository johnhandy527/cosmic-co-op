"""Patch SDL 3.2.10's Metal GPU backend (idempotent).

Change 1 (iOS/tvOS only, off unless asked for): a minimum time on screen for each presented
picture. When the hint G2C_METAL_MIN_FRAME_DURATION holds a duration in seconds (Galaxy2Coop sets
1/60 on iOS), each drawable is presented with -[MTLCommandBuffer presentDrawable:
afterMinimumDuration:], which Apple recommends for holding a steady rate below the display's: a
ProMotion (120 Hz) iPad then shows every picture for exactly two refreshes, instead of one or three
depending on when the frame happened to be ready, and the window loop no longer spins at 120 Hz
redrawing the same picture (half the GPU work and heat on that thread). With the hint unset or 0
the backend presents as before.

Usage: python patch_sdl_metal.py <SDL source dir>
"""
import os
import sys

MARK_MIN = '/* galaxy2coop: minimum present duration */'


def main():
    path = os.path.join(sys.argv[1], 'src', 'gpu', 'metal', 'SDL_gpu_metal.m')
    s = open(path, encoding='utf-8').read()
    orig = s

    def rep(a, b):
        nonlocal s
        if s.count(a) != 1:
            raise SystemExit('patch_sdl_metal: anchor not found once: ' + a[:70])
        s = s.replace(a, b, 1)

    if MARK_MIN not in s:
        rep('''            [metalCommandBuffer->handle presentDrawable:windowData->drawable];
''', '''            ''' + MARK_MIN + '''
#if defined(SDL_PLATFORM_IOS) || defined(SDL_PLATFORM_TVOS)
            {
                const char *g2cMinHint = SDL_GetHint("G2C_METAL_MIN_FRAME_DURATION");
                const double g2cMin = g2cMinHint ? SDL_atof(g2cMinHint) : 0.0;
                if (g2cMin > 0.0 && g2cMin < 1.0) {
                    if (@available(iOS 15.0, tvOS 15.0, *)) {
                        [metalCommandBuffer->handle presentDrawable:windowData->drawable afterMinimumDuration:g2cMin];
                    } else {
                        [metalCommandBuffer->handle presentDrawable:windowData->drawable];
                    }
                } else {
                    [metalCommandBuffer->handle presentDrawable:windowData->drawable];
                }
            }
#else
            [metalCommandBuffer->handle presentDrawable:windowData->drawable];
#endif
''')

    if s != orig:
        open(path, 'w', encoding='utf-8').write(s)
        print('patch_sdl_metal: patched ' + path)
    else:
        print('patch_sdl_metal: already patched')


if __name__ == '__main__':
    main()
