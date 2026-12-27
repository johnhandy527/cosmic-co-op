"""Patch SDL 3.2.10's UIKit gamepad event delivery (idempotent).

SDL 3.2.10's GameController joystick backend does not install the GCEventInteraction
that iOS 18+ uses to deliver gamepad events to an app instead of UIKit navigation.
Newer SDL releases do this in IOS_JoystickInit and whenever a UIKit view is installed.
This keeps the project's pinned SDL version while adding that small compatibility fix.

Usage: python patch_sdl_gamepad.py <SDL source dir>
"""
import os
import sys

MARK = '/* galaxy2coop: gamepad event interaction */'


def main():
    root = sys.argv[1]

    def filename(relative):
        return os.path.join(root, relative)

    def read(relative):
        with open(filename(relative), encoding='utf-8') as f:
            return f.read()

    def write(relative, text):
        with open(filename(relative), 'w', encoding='utf-8') as f:
            f.write(text)
        print('patch_sdl_gamepad: patched ' + filename(relative))

    def replace_once(text, anchor, replacement, label):
        if text.count(anchor) != 1:
            raise SystemExit('patch_sdl_gamepad: anchor not found once: ' + label)
        return text.replace(anchor, replacement, 1)

    # Declare the two helpers beside SDL's other UIKit video helpers.
    relative = 'src/video/uikit/SDL_uikitvideo.h'
    text = read(relative)
    if 'UIKit_SetViewGameControllerInteraction' not in text:
        text = replace_once(
            text,
            '''#endif\n\n#endif // __OBJC__\n''',
            '''extern void UIKit_SetGameControllerInteraction(bool enabled);\nextern void UIKit_SetViewGameControllerInteraction(UIView *view, bool enabled);\n\n#endif\n\n#endif // __OBJC__\n''',
            'SDL_uikitvideo.h declarations')
        write(relative, text)
    else:
        print('patch_sdl_gamepad: already patched ' + filename(relative))

    # Install/remove the interaction on UIKit windows and on each SDL view.
    # The view hook is needed because SDL creates its window after SDL_Init(GAMEPAD).
    relative = 'src/video/uikit/SDL_uikitvideo.m'
    text = read(relative)
    if MARK not in text:
        text = replace_once(
            text,
            '''#import <UIKit/UIKit.h>\n''',
            '''#import <UIKit/UIKit.h>\n#import <GameController/GameController.h>\n''',
            'GameController import')
        anchor = '''\n#endif\n\nvoid UIKit_ForceUpdateHomeIndicator(void)\n'''
        addition = r'''
#endif

/* galaxy2coop: gamepad event interaction */
void UIKit_SetGameControllerInteraction(bool enabled)
{
#ifndef SDL_PLATFORM_TVOS
    if (@available(iOS 13.0, tvOS 13.0, *)) {
        NSSet<UIScene *> *connectedScenes = [UIApplication sharedApplication].connectedScenes;
        for (UIScene *scene in connectedScenes) {
            if (![scene isKindOfClass:[UIWindowScene class]]) {
                continue;
            }
            UIWindowScene *windowScene = (UIWindowScene *)scene;
            for (UIWindow *window in windowScene.windows) {
                UIKit_SetViewGameControllerInteraction(window, enabled);
            }
        }
    }
#endif // !SDL_PLATFORM_TVOS
}

void UIKit_SetViewGameControllerInteraction(UIView *view, bool enabled)
{
#if !defined(SDL_PLATFORM_TVOS) && (defined(SDL_PLATFORM_VISIONOS) || \
       (defined(SDL_PLATFORM_IOS) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 180000))
    if (view == nil) {
        return;
    }
    if (@available(iOS 18.0, visionOS 2.0, *)) {
        if (enabled) {
            // Make repeated view/window setup harmless.
            for (id<UIInteraction> entry in view.interactions) {
                if ([entry isKindOfClass:[GCEventInteraction class]]) {
                    GCEventInteraction *existing = (GCEventInteraction *)entry;
                    if (existing.handledEventTypes == GCUIEventTypeGamepad) {
                        return;
                    }
                }
            }
            GCEventInteraction *interaction = [[GCEventInteraction alloc] init];
            interaction.handledEventTypes = GCUIEventTypeGamepad;
            [view addInteraction:interaction];
        } else {
            for (id<UIInteraction> entry in [view.interactions copy]) {
                if ([entry isKindOfClass:[GCEventInteraction class]]) {
                    GCEventInteraction *interaction = (GCEventInteraction *)entry;
                    if (interaction.handledEventTypes == GCUIEventTypeGamepad) {
                        [view removeInteraction:interaction];
                    }
                }
            }
        }
    }
#endif // iOS 18+ / visionOS 2.0+
}

void UIKit_ForceUpdateHomeIndicator(void)
'''
        text = replace_once(text, anchor, addition, 'UIKit interaction functions')
        write(relative, text)
    else:
        print('patch_sdl_gamepad: already patched ' + filename(relative))

    relative = 'src/video/uikit/SDL_uikitviewcontroller.m'
    text = read(relative)
    if 'UIKit_SetViewGameControllerInteraction(view, true)' not in text:
        text = replace_once(
            text,
            '''- (void)setView:(UIView *)view\n{\n    [super setView:view];\n\n    [view addSubview:textField];\n''',
            '''- (void)setView:(UIView *)view\n{\n    [super setView:view];\n\n    if (SDL_WasInit(SDL_INIT_JOYSTICK)) {\n        UIKit_SetViewGameControllerInteraction(view, true);\n    }\n\n    [view addSubview:textField];\n''',
            'view controller gamepad interaction')
        write(relative, text)
    else:
        print('patch_sdl_gamepad: already patched ' + filename(relative))

    relative = 'src/joystick/apple/SDL_mfijoystick.m'
    text = read(relative)
    if 'UIKit_SetGameControllerInteraction(true)' not in text:
        text = replace_once(
            text,
            '''#include "../../events/SDL_events_c.h"\n''',
            '''#include "../../events/SDL_events_c.h"\n#ifdef SDL_VIDEO_DRIVER_UIKIT\n#include "../../video/uikit/SDL_uikitvideo.h"\n#endif\n''',
            'UIKit video include')
        text = replace_once(
            text,
            '''#endif // SDL_JOYSTICK_MFI\n    }\n\n    return true;\n}\n\nstatic int IOS_JoystickGetCount(void)\n''',
            '''#endif // SDL_JOYSTICK_MFI\n\n#ifdef SDL_VIDEO_DRIVER_UIKIT\n        UIKit_SetGameControllerInteraction(true);\n#endif\n    }\n\n    return true;\n}\n\nstatic int IOS_JoystickGetCount(void)\n''',
            'joystick initialization interaction')
        text = replace_once(
            text,
            '''        while (deviceList != NULL) {\n            IOS_RemoveJoystickDevice(deviceList);\n        }\n    }\n\n    numjoysticks = 0;\n''',
            '''        while (deviceList != NULL) {\n            IOS_RemoveJoystickDevice(deviceList);\n        }\n\n#ifdef SDL_VIDEO_DRIVER_UIKIT\n        UIKit_SetGameControllerInteraction(false);\n#endif\n    }\n\n    numjoysticks = 0;\n''',
            'joystick shutdown interaction')
        write(relative, text)
    else:
        print('patch_sdl_gamepad: already patched ' + filename(relative))


if __name__ == '__main__':
    main()
