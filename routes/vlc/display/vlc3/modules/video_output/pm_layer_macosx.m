// SPDX-License-Identifier: GPL-3.0-or-later
// pm_layer_macosx: the layer with a film's HDR pictures; see pm_layer_macosx.h. Without ARC, as VLC's own files.
#ifdef HAVE_CONFIG_H
# include "config.h"
#endif
#import <QuartzCore/QuartzCore.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include "pm_layer_macosx.h"
#include "pm_layer_place.h"

enum { FLOAT_BITS = 64 };   /* of a pixel: four half floats */

@interface PushMPCHdrLayer : CAOpenGLLayer
{
    CGLPixelFormatObj _format;
    CGLContextObj _context;
    NSLock *_display;          /* a thread at a time asks for a drawing: the film's, or the main one at a new size */
    GLuint _picture;           /* 0: none, or no more */
    GLuint _shown;             /* the one drawn last */
    video_format_t _film;      /* in that picture, and the window it was made for */
    vout_display_cfg_t _window;
    vlc_object_t *_log;        /* nil once the output goes */
    pm_layer_seen _seen;
}
- (instancetype)initWithFormat:(CGLPixelFormatObj)format context:(CGLContextObj)context log:(vlc_object_t *)log;
- (BOOL)take:(GLuint)picture film:(const video_format_t *)film window:(const vout_display_cfg_t *)window;
- (void)end;
- (void)isThere;
- (pm_layer_seen)seen;
@end

@implementation PushMPCHdrLayer

- (instancetype)initWithFormat:(CGLPixelFormatObj)format context:(CGLContextObj)context log:(vlc_object_t *)log
{
    self = [super init];
    if (!self)
        return nil;
    _format = CGLRetainPixelFormat(format);
    _context = CGLRetainContext(context);
    _display = [[NSLock alloc] init];
    _log = log;
    self.asynchronous = NO;                      /* a drawing where PM_LayerShow asks for one, and at a new size */
    self.needsDisplayOnBoundsChange = YES;
    self.opaque = YES;
    self.contentsFormat = kCAContentsFormatRGBA16Float;
    self.wantsExtendedDynamicRangeContent = YES;
    CGColorSpaceRef pq = CGColorSpaceCreateWithName(kCGColorSpaceITUR_2100_PQ);
    self.colorspace = pq;
    CGColorSpaceRelease(pq);
    return self;
}

- (void)dealloc
{
    CGLReleaseContext(_context);
    CGLReleasePixelFormat(_format);
    [_display release];
    [super dealloc];
}

- (BOOL)take:(GLuint)picture film:(const video_format_t *)film window:(const vout_display_cfg_t *)window   /* NO: it is there already */
{
    @synchronized (self) {                       /* a drawing of the one before is over */
        _picture = picture;
        _film = *film;
        _film.p_palette = NULL;                  /* the output's own */
        _window = *window;
        return _picture != _shown;
    }
}

- (void)end
{
    @synchronized (self) {
        _picture = 0;
        _log = NULL;
    }
}

- (void)isThere
{
    @synchronized (self) {
        _seen.there = true;
    }
}

- (pm_layer_seen)seen
{
    @synchronized (self) {
        return _seen;
    }
}

- (void)display
{
    [_display lock];
    [super display];
    [CATransaction flush];
    [_display unlock];
}

- (CGLPixelFormatObj)copyCGLPixelFormatForDisplayMask:(uint32_t)mask
{
    (void)mask;
    return CGLRetainPixelFormat(_format);
}

- (CGLContextObj)copyCGLContextForPixelFormat:(CGLPixelFormatObj)format
{
    (void)format;
    return CGLRetainContext(_context);
}

- (BOOL)canDrawInCGLContext:(CGLContextObj)context pixelFormat:(CGLPixelFormatObj)format forLayerTime:(CFTimeInterval)time displayTime:(const CVTimeStamp *)stamp
{
    (void)context; (void)format; (void)time; (void)stamp;
    @synchronized (self) {
        return _picture != 0;
    }
}

- (void)drawInCGLContext:(CGLContextObj)context pixelFormat:(CGLPixelFormatObj)format forLayerTime:(CFTimeInterval)time displayTime:(const CVTimeStamp *)stamp
{
    CGLLockContext(context);
    CGLSetCurrentContext(context);
    @synchronized (self) {
        if (_picture != 0) {
            GLint port[4] = { 0, 0, 0, 0 };
            GLboolean floats = GL_FALSE;
            glGetIntegerv(GL_VIEWPORT, port);
            glGetIntegerv(GL_RED_BITS, &_seen.bits);
            glGetBooleanv(GL_RGBA_FLOAT_MODE_ARB, &floats);
            const bool other = port[2] != _seen.width || port[3] != _seen.height;
            _seen.width = port[2];
            _seen.height = port[3];
            _seen.floats = floats;
            _shown = _picture;
            const bool first = _seen.drawn++ == 0;
            if ((first || other) && _log)
                msg_Generic(_log, first ? VLC_MSG_INFO : VLC_MSG_DBG, "PushMPC SDR to HDR: the layer draws %dx%d with %d bits a colour, %s", port[2], port[3], _seen.bits, floats ? "floats" : "no floats");
            glClearColor(0.f, 0.f, 0.f, 1.f);
            glClear(GL_COLOR_BUFFER_BIT);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, _picture);
            /* the picture over the whole layer; at a new size, until the window stands still and the film is made for it, so that the film stands where it will */
            GLint w = 0, h = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
            float at[4];
            PM_LayerPlace(&_film, &_window, w, h, port[2], port[3], at);
            _seen.across = at[2] - at[0];
            _seen.up = at[3] - at[1];
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
            glBegin(GL_TRIANGLE_STRIP);
            for (int i = 0; i < 4; i++) {
                glTexCoord2f(i & 1, i >> 1);
                glVertex2f(at[(i & 1) * 2] * 2 - 1, at[(i >> 1) * 2 + 1] * 2 - 1);
            }
            glEnd();
            glBindTexture(GL_TEXTURE_2D, 0);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        }
    }
    [super drawInCGLContext:context pixelFormat:format forLayerTime:time displayTime:stamp];   /* sends it off */
    CGLUnlockContext(context);
}

@end

/* the view that has the layer: it takes no mouse, so VLC's view beneath gets it as ever */
@interface PushMPCHdrView : NSView <CALayerDelegate, NSViewLayerContentScaleDelegate>
{
    PushMPCHdrLayer *_hdr;
}
- (instancetype)initWithFrame:(NSRect)frame layer:(PushMPCHdrLayer *)layer;
@end

@implementation PushMPCHdrView

- (instancetype)initWithFrame:(NSRect)frame layer:(PushMPCHdrLayer *)layer
{
    self = [super initWithFrame:frame];
    if (!self)
        return nil;
    _hdr = [layer retain];
    _hdr.delegate = self;
    self.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    self.wantsLayer = YES;
    return self;
}

- (void)dealloc
{
    _hdr.delegate = nil;
    [_hdr release];
    [super dealloc];
}

- (CALayer *)makeBackingLayer
{
    return _hdr;
}

- (BOOL)isOpaque
{
    return YES;
}

- (NSView *)hitTest:(NSPoint)point
{
    (void)point;
    return nil;
}

- (void)viewDidMoveToWindow
{
    [super viewDidMoveToWindow];
    if (self.window)
        _hdr.contentsScale = self.window.backingScaleFactor;
}

- (BOOL)layer:(CALayer *)layer shouldInheritContentsScale:(CGFloat)scale fromWindow:(NSWindow *)window   /* another screen: its pixels */
{
    (void)layer; (void)scale; (void)window;
    return YES;
}

@end

struct pm_layer {
    PushMPCHdrLayer *layer;
    PushMPCHdrView *view;                        /* the main thread's; made there */
};

static CGLPixelFormatObj FloatFormat(void)
{
    const CGLPixelFormatAttribute with[] = { kCGLPFAAccelerated, kCGLPFANoRecovery, kCGLPFAAllowOfflineRenderers, kCGLPFAColorSize, FLOAT_BITS, kCGLPFAColorFloat, 0 };
    CGLPixelFormatObj format = NULL;
    GLint count = 0;
    if (CGLChoosePixelFormat(with, &format, &count) != kCGLNoError || !format)   /* no accelerated one: a virtual Mac, as in macosx.m */
        CGLChoosePixelFormat(with + 2, &format, &count);
    return format;
}

pm_layer *PM_LayerCreate(vlc_object_t *log, NSView *view, CGLContextObj context)
{
    @autoreleasepool {
        CGLPixelFormatObj format = FloatFormat();
        CGLContextObj own = NULL;
        CGLError error = kCGLNoError;
        pm_layer *l = NULL;
        if (!format)
            msg_Warn(log, "PushMPC SDR to HDR: this Mac's OpenGL has no float pictures for a window");
        else if ((error = CGLCreateContext(format, context, &own)) != kCGLNoError)
            msg_Warn(log, "PushMPC SDR to HDR: this Mac's OpenGL does not share pictures between the window and a float layer (%s)", CGLErrorString(error));
        else if ((l = calloc(1, sizeof(*l))) != NULL) {
            PushMPCHdrLayer *layer = [[PushMPCHdrLayer alloc] initWithFormat:format context:own log:log];
            l->layer = layer;
            [view retain];
            dispatch_async(dispatch_get_main_queue(), ^{
                /* in the order of the main thread's work: a layer that was ended meanwhile is taken away by a later block */
                l->view = [[PushMPCHdrView alloc] initWithFrame:view.bounds layer:layer];
                [layer setNeedsDisplay];
                [view addSubview:l->view];
                [layer isThere];
                [view release];
            });
        }
        if (own) CGLReleaseContext(own);         /* the layer holds them */
        if (format) CGLReleasePixelFormat(format);
        return l;
    }
}

void PM_LayerShow(pm_layer *l, GLuint picture, const video_format_t *film, const vout_display_cfg_t *window)
{
    @autoreleasepool {
        CGLContextObj was = CGLGetCurrentContext();
        const BOOL other = [l->layer take:picture film:film window:window];
        if (other && [l->layer seen].there)
            [l->layer display];
        CGLSetCurrentContext(was);
    }
}

void PM_LayerEnd(pm_layer *l)
{
    [l->layer end];
    dispatch_async(dispatch_get_main_queue(), ^{
        [l->view removeFromSuperview];
        [l->view release];
        [l->layer release];
        free(l);
    });
}

pm_layer_seen PM_LayerSeen(pm_layer *l)
{
    return [l->layer seen];
}
