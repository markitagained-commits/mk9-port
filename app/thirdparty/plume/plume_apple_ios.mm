//
// plume - ios-port (2026-11-30): the iOS (UIKit) side of plume_apple.h.
//
// On iOS plume's RenderWindow carries the CAMetalLayer of SDL's Metal view in `view` (VkMetalSurfaceCreateInfoEXT)
// and the SDL window in `window`. CocoaWindow reads the drawable size from the layer (pixels, like NSWindow's
// backing size on macOS), so the swapchain extent follows rotation and the safe area without touching UIKit off the
// main thread. Only the Vulkan backend is built on iOS (plume_metal.cpp / plume_apple.mm are macOS only).
//

#include "plume_apple.h"

#import <Foundation/Foundation.h>
#import <QuartzCore/CAMetalLayer.h>
#import <UIKit/UIKit.h>

namespace plume {
    RenderDeviceVendor getRenderDeviceVendor(uint64_t registryID) {
        (void)registryID;
        return RenderDeviceVendor::APPLE;
    }

    CocoaWindow::CocoaWindow(void *window) : windowHandle(window) {
        cachedAttributes = {};
        cachedRefreshRate.store(60);
        updateWindowAttributesInternal(true);
        updateRefreshRateInternal(true);
    }

    CocoaWindow::~CocoaWindow() = default;

    void CocoaWindow::updateWindowAttributesInternal(bool forceSync) {
        (void)forceSync;
        if (windowHandle == nullptr) {
            return;
        }
        CAMetalLayer *layer = (__bridge CAMetalLayer *)windowHandle;
        CGSize size = layer.drawableSize;
        if (size.width <= 0 || size.height <= 0) {
            const CGFloat scale = layer.contentsScale > 0 ? layer.contentsScale : 1.0;
            size = CGSizeMake(layer.bounds.size.width * scale, layer.bounds.size.height * scale);
        }
        std::lock_guard<std::mutex> lock(attributesMutex);
        cachedAttributes.x = 0;
        cachedAttributes.y = 0;
        cachedAttributes.width = int(size.width);
        cachedAttributes.height = int(size.height);
    }

    void CocoaWindow::updateRefreshRateInternal(bool forceSync) {
        (void)forceSync;
        // iPhone XR: 60 Hz. ProMotion devices report 120; the app paces to 60 itself.
        NSInteger fps = 60;
        if ([NSThread isMainThread]) {
            fps = UIScreen.mainScreen.maximumFramesPerSecond;
        }
        cachedRefreshRate.store(fps > 0 ? int(fps) : 60);
    }

    void CocoaWindow::getWindowAttributes(CocoaWindowAttributes *attributes) const {
        const_cast<CocoaWindow *>(this)->updateWindowAttributesInternal(false);
        std::lock_guard<std::mutex> lock(attributesMutex);
        *attributes = cachedAttributes;
    }

    int CocoaWindow::getRefreshRate() const {
        return cachedRefreshRate.load();
    }

    void CocoaWindow::toggleFullscreen() {
        // Always fullscreen on iOS.
    }
}
