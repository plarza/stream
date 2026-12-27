// Aza's engine and Stream's core, for the app around them. The system has names of its own for two of the engine's.
#pragma once
#import <Metal/Metal.h>
#import <TargetConditionals.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#else
#import <AppKit/AppKit.h>
#endif
#define Color AzColor
#define Rect AzRect
#include "stream_ui.h"
#undef Rect
#import "pictures.h"
#import "view.h"
#undef Color
