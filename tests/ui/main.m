// The interface on a made-up library, with no window and no network.
//   main shots OUT        its screens, as pictures
//   main films OUT        what moves, picture by picture
//   main bench            what a frame costs while things move, on a 4K screen and on an iPhone's
//   main window           how steadily frames come in a window, which nobody sees
//   main check            what went wrong once
//   main play N           N random things a person could do, for the sanitizers to watch
#import "view.h"
#import "pictures.h"
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#define Rect AzRect
#include "app.h"
#undef Rect
#include "fake.h"
#define Rect AzRect
#include "robot.h"
#undef Rect

static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static AzGpu *gpu;
static NSString *covers;
static AzApp app;
static float W, H, K;
static double now = 1000;

static bool behind;   // covers come from another thread, as in the app
static void picture_now(const char *art, int layer);
static bool picture(const char *art, int layer) {
  if (!behind) return picture_now(art, layer), true;
  NSString *a = @(art);
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ picture_now(a.UTF8String, layer); });
  return false;
}
static bool framed;                                           // every cover has a bright frame round it, so that a part that is missing is seen
static CGImageRef a_frame(int n) CF_RETURNS_RETAINED {
  CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef c = CGBitmapContextCreate(NULL, n, n, 8, 0, rgb, (CGBitmapInfo)kCGImageAlphaNoneSkipLast);
  CGContextSetRGBFillColor(c, 1, 0, 1, 1), CGContextFillRect(c, CGRectMake(0, 0, n, n));
  CGContextSetRGBFillColor(c, 0, .5, 0, 1), CGContextFillRect(c, CGRectInset(CGRectMake(0, 0, n, n), n * .08, n * .08));
  CGImageRef i = CGBitmapContextCreateImage(c);
  CGContextRelease(c), CGColorSpaceRelease(rgb);
  return i;
}
static void put(const char *art, int layer, NSString *keep, void (^there)(Color)) {
  if (framed && strcmp(art, "me") && strncmp(art, "label", 5) && strncmp(art, "press", 5)) {
    CGImageRef i = a_frame(layer >= AZ_FULL ? AZ_GREAT : layer >= AZ_SMALL ? AZ_THUMB : AZ_COVER);
    az_gpu_picture(gpu, layer, i, nil, there);
    return CGImageRelease(i);
  }
  if (az_gpu_kept(gpu, layer, keep, there)) return;
  CGImageRef image = az_printed(@(art), layer >= AZ_FULL ? AZ_GREAT : layer >= AZ_SMALL ? AZ_THUMB : AZ_COVER);
  if (!image) {
    CGImageSourceRef s = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:[covers stringByAppendingPathComponent:strcmp(art, "me") ? @(art) : @"9.jpg"]], NULL);
    image = s ? CGImageSourceCreateImageAtIndex(s, 0, NULL) : NULL;
    if (s) CFRelease(s);
  }
  if (!image) return there((Color){.a = -1});
  az_gpu_picture(gpu, layer, image, keep, there);
  CGImageRelease(image);
}
static void picture_now(const char *art, int layer) {
  if (!gpu) {
    Color c = {.3f, .5f, .7f, 1};
    ui_pictured(layer, art, rand() % 9 ? &c : NULL);
    return;
  }
  __block Color color;
  dispatch_semaphore_t done = dispatch_semaphore_create(0);
  put(art, layer, az_picture_kept(@(art), layer >= AZ_FULL ? AZ_GREAT : layer >= AZ_SMALL ? AZ_THUMB : AZ_COVER), ^(Color c) {
    color = c;
    dispatch_semaphore_signal(done);
  });
  dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
  az_lock();
  ui_pictured(layer, art, color.a < 0 ? NULL : &color);
  az_unlock();
  az_wake();
}
static void wish(UiWish w, const char *text) { (void)w, (void)text; }

static void screen(bool wide, float w, float h, float k) {
  az_still |= getenv("STILL") != NULL;                      // as with less motion
  ui_close();
  W = w;
  H = h;
  K = k;
  app = ui_open((StreamCore *)&W, (UiHost){wish, picture}, wide);
  ui_me((UiMe){.name = "aiden", .handle = "aiden", .signed_in = true, .picture = true});
}
static AzRect safe(void) { return W < 600 ? (AzRect){0, 59, W, H - 93} : (AzRect){0, 0, W, H}; }
static AzOut frame(void) {
  az_begin(W, H, K, now);
  app.draw(W, H, K, now, safe());
  return az_end();
}
static void run(double seconds) {
  for (int n = (int)(seconds * 120); n--;) {
    fake_now = now += 1 / 120.0;
    app.step(1 / 120.f, now);
  }
}
static id<MTLTexture> target(MTLStorageMode mode) {
  MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:W * K height:H * K mipmapped:NO];
  t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  t.storageMode = mode;
  return [dev newTextureWithDescriptor:t];
}
// One frame seen through to the GPU, so that what can be touched is known and no letter is lost.
static void look(void) {
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  az_gpu_draw(gpu, cb, frame(), target(MTLStorageModePrivate));
  [cb commit];
}
static void tap(float x, float y) {
  app.touch(AZ_TOUCH, x, y, now);
  app.touch(AZ_UP, x, y, now + .05);
}
static void touch_named(const char *name) {
  look();
  int n;
  const AzHot *all = az_hots(&n);
  for (int i = n; i--;)
    if (all[i].label && !strcmp(all[i].label, name)) return tap(all[i].r.x + all[i].r.w / 2, all[i].r.y + all[i].r.h / 2);
  printf("nothing here is called %s\n", name);
}
static const StreamItem *playlist(int i) {
  StreamShelf *s = stream_shelf_open(NULL, STREAM_PLAYLISTS, NULL);
  const StreamItems *all = stream_shelf(s);
  stream_release(all);
  stream_shelf_close(s);
  return all->items + i;
}
static void drag(float x, float y, float dx, float dy, bool let_go) {
  app.touch(AZ_TOUCH, x, y, now);
  for (int i = 1; i <= 16; i++) {
    run(1 / 120.0);
    app.touch(AZ_MOVE, x + dx * i / 16, y + dy * i / 16, now);
  }
  if (let_go) app.touch(AZ_UP, x + dx, y + dy, now);
}

// ---- pictures

static NSString *out;
static void save(NSString *name) {
  id<MTLTexture> t = target(MTLStorageModeShared);
  for (int i = 0; i < 4; i++) {   // covers asked for by one frame are in the next
    fake_now = now += .001;
    app.step(.001f, now);
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    az_gpu_draw(gpu, cb, frame(), t);
    [cb commit];
    [cb waitUntilCompleted];
  }
  int w = (int)t.width, h = (int)t.height;
  uint8_t *p = malloc((size_t)w * h * 4);
  [t getBytes:p bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
  CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef c = CGBitmapContextCreate(p, w, h, 8, w * 4, rgb, (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
  CGImageRef image = CGBitmapContextCreateImage(c);
  CGImageDestinationRef d = CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:[NSString stringWithFormat:@"%@/%@.png", out, name]], (__bridge CFStringRef)UTTypePNG.identifier, 1, NULL);
  CGImageDestinationAddImage(d, image, NULL);
  CGImageDestinationFinalize(d);
  CFRelease(d);
  CGImageRelease(image);
  CGContextRelease(c);
  CGColorSpaceRelease(rgb);
  free(p);
}
static void settled(NSString *name) {
  look();
  run(1.5);
  save(name);
}
static void typed(const char *s) { az_text_changed(s); }

static void window_shots(void);
static void shots(void) {
  screen(false, 402, 874, 3);
  settled(@"p01-wall");
  fake_play(22, 4, 75000);
  settled(@"p02-wall-playing");
  app.wheel(AZ_FINGERS, 0, 130, 200, 400);
  settled(@"p03-scrolled");
  app.wheel(AZ_FINGERS, 0, -900, 200, 400), app.wheel(AZ_LIFTED, 0, 0, 200, 400);
  app.pinch(AZ_TOUCH, 1, 200, 400);
  app.pinch(AZ_UP, 3.2f, 200, 400);
  settled(@"p04-one");
  app.pinch(AZ_TOUCH, 1, 200, 400);
  app.pinch(AZ_UP, .2f, 200, 400);
  settled(@"p05-many");
  app.pinch(AZ_TOUCH, 1, 200, 400);
  app.pinch(AZ_UP, 2, 200, 400);
  look();
  run(1);
  look();
  tap(200, 200);
  run(.16);
  save(@"p06-opening");
  settled(@"p07-album");
  app.wheel(AZ_FINGERS, 0, 420, 200, 400);
  settled(@"p08-album-down");
  app.key(27, false);
  run(1);
  look();
  tap(70, 180);
  settled(@"p09-playlist");
  app.key(27, false);
  run(1);
  look();
  tap(150, 85);
  settled(@"p10-search-empty");
  typed("ty");
  settled(@"p11-search");
  typed("the line");
  settled(@"p11-search-line");
  typed("ty");
  look();
  run(.5);
  tap(200, 200);
  settled(@"p12-artist");
  app.wheel(AZ_FINGERS, 0, 760, 200, 400);
  settled(@"p13-artist-down");
  app.key(27, false);
  run(1);
  app.key(27, false);
  run(1);
  look();
  tap(150, 812);
  run(.16);
  save(@"p14-player-opening");
  settled(@"p15-player");
  for (int i = 0; i < 240; i++) run(1 / 120.0), look();
  save(@"p15-player-heard");
  {                                                           // moved through, and the finger is still there
    look();
    int n;
    const AzHot *all = az_hots(&n);
    AzRect r = {};
    for (int i = 0; i < n; i++)
      if (all[i].what == H_SCRUB) r = all[i].r;
    drag(r.x + r.w * .3f, r.y + r.h / 2, r.w * .4f, 0, false);
    settled(@"p15-player-scrubbed");
    app.touch(AZ_GONE, 0, 0, now);
    run(1);
  }
  tap(42, 814);
  settled(@"p16-lyrics");
  tap(360, 814);
  settled(@"p17-queue");
  app.key(27, false);
  run(1);
  look();
  tap(364, 85);
  settled(@"p18-settings");
  az_menu_close();
  run(1);
  look();
  app.touch(AZ_TOUCH, 200, 200, now);
  run(.6);
  app.touch(AZ_UP, 200, 200, now);
  settled(@"p19-choices");
  app.key(27, false);
  run(1);
  az_lock(), say_undo("Removed 1 song"), az_unlock();
  run(.3);
  look();
  save(@"p19-undo");
  run(6);

  ui_show(playlist(1));
  settled(@"p20-playlist");
  touch_named("More");
  run(1);
  touch_named("Edit songs");
  settled(@"p21-editing");
  ui_player(-1);
  app.key(27, false);
  run(1);
  int had = fake_playlists;
  fake_playlists = -1;
  settled(@"p22-nothing");
  fake_playlists = had;
}
static void window_shots(void) {
  screen(true, 1440, 900, 2);
  settled(@"m01-wall");
  fake_play(9, 2, 63000);
  look();
  app.pointer(640, 420);
  settled(@"m02-wall-hover");
  app.pointer(700, 900 - 76);
  settled(@"m02-song-stands-up");
  app.pointer(700, 400);
  run(.5);
  app.wheel(AZ_FINGERS, 0, 330, 700, 400);
  settled(@"m03-wall-down");
  app.wheel(AZ_FINGERS, 0, -900, 700, 400); app.wheel(AZ_LIFTED, 0, 0, 700, 400);
  app.pinch(AZ_TOUCH, 1, 700, 400);
  app.pinch(AZ_UP, 1.9f, 700, 400);
  settled(@"m04-wall-near");
  app.pinch(AZ_TOUCH, 1, 700, 400);
  app.pinch(AZ_UP, .3f, 700, 400);
  settled(@"m05-wall-far");
  app.pinch(AZ_TOUCH, 1, 700, 400);
  app.pinch(AZ_UP, 1.8f, 700, 400);
  app.wheel(AZ_FINGERS, 0, -5000, 700, 400);
  app.pointer(-1, -1);
  run(1);
  look();
  tap(400, 180);
  run(.16);
  save(@"m06-opening");
  settled(@"m07-page");
  touch_named("See the cover");
  settled(@"m08-cover");
  app.key(27, false);
  run(1);
  ui_show(playlist(1));
  settled(@"m08-playlist");
  touch_named("Find");
  typed("night");
  settled(@"m09-find");
  app.key(27, false);
  az_command = true;
  look();
  tap(900, 200);
  look();
  tap(900, 288);
  az_command = false;
  settled(@"m10-picked");
  app.pointer(900, 250);
  settled(@"m10-row");
  app.secondary(900, 200);
  settled(@"m10-picked-choices");
  for (int i = 0; i < 5; i++) app.key(27, false), run(1);
  run(1);
  touch_named("Queue");
  settled(@"m11-beside-queue");
  touch_named("Lyrics");
  settled(@"m12-beside-lyrics");
  touch_named("Lyrics");
  run(1);
  app.key('?', false);
  settled(@"m13-search-empty");
  touch_named("History");
  settled(@"m14-history");
  touch_named("Downloaded");
  settled(@"m15-downloaded");
  app.key(27, false);
  run(1);
  touch_named("Uploads");
  run(1);
  touch_named("Albums");
  settled(@"m16-uploads");
  app.key(27, false);
  run(1);
  app.key('?', false);
  typed("ty");
  settled(@"m17-search");
  tap(600, 150);
  settled(@"m18-artist");
  app.wheel(AZ_FINGERS, 0, 2700, 900, 500);
  settled(@"m19-artist-down");
  app.key(27, false);
  run(1);
  app.key(27, false);
  run(1);
  ui_player(0);
  settled(@"m20-player");
  touch_named("Moving colours");
  for (int i = 0; i < 240; i++) run(1 / 120.0), look();   // until the music has gone out to the edges
  save(@"m21-player-colours");
  touch_named("Moving colours");
  ui_player(1);
  settled(@"m22-lyrics");
  ui_player(2);
  settled(@"m23-queue");
  app.key(27, false);
  run(1);
  ui_settings("");
  settled(@"m24-settings");
  az_menu_close();
  run(1);
  ui_new_playlist(false);
  settled(@"m25-new-playlist");
  az_menu_close();
  run(1);
  look();
  app.secondary(620, 300);
  settled(@"m26-choices");
  app.key(27, false);
  static const float sizes[][2] = {{1920, 1050}, {900, 600}};
  for (int i = 0; i < 2; i++) {
    screen(true, sizes[i][0], sizes[i][1], 2);
    fake_play(22, 4, 75000);
    settled([NSString stringWithFormat:@"w%d-wall", i]);
    ui_show(playlist(1));
    run(1.5);
    settled([NSString stringWithFormat:@"w%d-list", i]);
    ui_player(0);
    settled([NSString stringWithFormat:@"w%d-player", i]);
    ui_player(1);
    settled([NSString stringWithFormat:@"w%d-lyrics", i]);
    ui_player(-1);
    run(1);
    app.key('?', false);
    typed("ty");
    settled([NSString stringWithFormat:@"w%d-search", i]);
    app.key('d', false);
    app.key('\n', false);
    settled([NSString stringWithFormat:@"w%d-artist", i]);
    app.key(27, false);
    run(1);
    app.key(27, false);
    run(1);
  }
}

// ---- all of every cover is there. Whatever stands in a scene, whatever is drawn round it: a sleeve's frame is seen on all four sides of it, at every
// moment of what it does. A sharper picture can't say that, for it lacks the same.
static int pieces, missing_;
static void whole(NSString *where, float top, float foot, bool stickers) {
  static id<MTLTexture> t;
  if (!t || t.width != (int)(W * K) || t.height != (int)(H * K)) t = target(MTLStorageModeShared);
  az_scenes_gone();                                           // each is drawn again, so that it is known where all of it stands
  AzOut o = frame();
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  az_gpu_draw(gpu, cb, o, t);
  [cb commit], [cb waitUntilCompleted];
  Vec4 on_it[16] = {};
  for (int i = 0; i < o.cmd_count; i++)
    for (uint32_t k = 0; o.cmds[i].op == OP_SHAPES && k < o.cmds[i].b; k++)
      if (o.cmds[i].c < 16 && o.shapes[o.cmds[i].a + k].id[0] == 5 && o.shapes[o.cmds[i].a + k].c0.a > .98f) on_it[o.cmds[i].c] = o.shapes[o.cmds[i].a + k].rect;
  uint32_t number = 0;
  const Frame *f = NULL;
  int before = missing_;
  for (int i = 0; i < o.cmd_count; i++) {
    Cmd c = o.cmds[i];
    if (c.op == OP_SCENE) number = c.a, f = (const Frame *)(o.frames + c.d * AZ_FRAME_STRIDE);
    if (c.op != OP_BOXES || !f || number >= 16 || on_it[number].z <= 0) continue;
    for (uint32_t n = 0; n < c.b; n++) {
      const Body *b = o.bodies + c.a + n;
      if (b->id[2] & 3 || b->id[3] != 0xffffffff || b->side.a < 1) continue;   // a reflection, one without a picture yet, or one behind another
      static const float at[8][2] = {{-.96f, -.96f}, {-.97f, 0}, {-.96f, .96f}, {0, .97f}, {0, -.97f}, {.96f, -.96f}, {.97f, 0}, {.96f, .96f}};
      for (int k = 0; k < (stickers ? 7 : 8); k++) {
        float x = at[k][0] * b->half.x, y = at[k][1] * b->half.y, z = b->half.z;
        float w[3] = {b->x.w + b->x.x * x + b->y.x * y + b->z.x * z, b->y.w + b->x.y * x + b->y.y * y + b->z.y * z, b->z.w + b->x.z * x + b->y.z * y + b->z.z * z}, q[4];
        for (int j = 0; j < 4; j++) q[j] = f->vp[j] * w[0] + f->vp[4 + j] * w[1] + f->vp[8 + j] * w[2] + f->vp[12 + j];
        Vec4 r = on_it[number];
        float px = r.x + q[0] / q[3] * r.z, py = r.y - q[1] / q[3] * r.w;
        if (px < 2 || px > W * K - 3 || py < top * K || py > foot * K) continue;
        uint8_t c4[4];
        [t getBytes:c4 bytesPerRow:4 fromRegion:MTLRegionMake2D((int)px, (int)py, 1, 1) mipmapLevel:0];
        pieces++;
        if (c4[2] - c4[1] > 40 && c4[0] - c4[1] > 40) continue;
        if (missing_++ - before < 3) printf("%s: a cover's %s is missing at %.0f, %.0f: it is %02x%02x%02x there\n", where.UTF8String, (const char *[]){"lower left", "left side", "upper left", "top", "foot", "lower right", "right side", "upper right"}[k], px / K, py / K, c4[2], c4[1], c4[0]);
      }
    }
  }
}
static void whole_while(NSString *where, double seconds, float top, float foot) {
  for (double t = 0; t < seconds; t += 1 / 30.0) run(1 / 30.0), whole(where, top, foot, false);
}
static int covers_are_whole(void) {
  framed = true;
  static const float windows[][2] = {{1440, 900}, {1920, 1080}, {720, 520}, {1000, 1300}};
  for (int i = 0; i < 4; i++) {
    float w = windows[i][0], h = windows[i][1];
    screen(true, w, h, 2);
    fake_play(9, 2, 63000), look(), run(1.5), look();
    whole(@"the wall", 90, h - 80, true);
    for (int k = 0; k < 6; k++) app.pointer(w * (.1f + .15f * k), h * .4f), run(.4), whole(@"the wall under the mouse", 90, h - 80, true);
    app.pointer(-1, -1), run(.5);
    ui_show(playlist(1)), look(), run(1.5), look(), whole(@"a playlist", 0, h - 80, false);
    app.key(27, false), run(1), look();
    const StreamPlayer *p = stream_player(NULL);
    open_album_of(p->track), stream_release(p), look(), run(.4), whole_while(@"an album that plays, opening", 1.2, 0, h - 80);
    look();
    for (int k = 0; k < 9; k++) app.pointer(60 + 40 * k, 100 + 30 * k), run(.1), whole(@"an album under the mouse", 0, h - 80, false);
    app.pointer(-1, -1);
    stream_toggle(NULL), whole_while(@"an album as it stops", 1, 0, h - 80), stream_toggle(NULL);
    app.key(27, false), run(1), look();
    for (int colours_ = 0; colours_ < 2; colours_++) {
      ui_player(0), look(), run(.4), whole_while(@"the player, opening", 1, 0, h - 170);
      for (int k = 0; k < 6; k++) app.pointer(w * k / 5, 200), run(.1), whole(@"the player under the mouse", 0, h - 170, false);
      app.pointer(-1, -1);
      stream_toggle(NULL), whole_while(@"the player as it stops", 1, 0, h - 170), stream_toggle(NULL), run(1);
      ui_player(1), whole_while(@"the player with words", 1, 0, h - 170), ui_player(0), run(1), look();
      touch_named("Moving colours"), run(.5), whole(@"the player in colours", 0, h - 170, false);
      ui_player(-1), run(1);
    }
  }
  screen(false, 402, 874, 3);
  fake_play(22, 4, 75000), look(), run(1.5), look();
  whole(@"a phone's wall", 120, 760, true);
  app.pinch(AZ_TOUCH, 1, 200, 400), app.pinch(AZ_UP, 3.2f, 200, 400), run(1.5), look(), whole(@"one to a row", 120, 760, true);
  const StreamPlayer *p = stream_player(NULL);
  open_album_of(p->track), stream_release(p), look(), run(.8), whole_while(@"a phone's album", 1.2, 60, 760), app.key(27, false), run(1), look();
  ui_player(0), look(), run(.4), whole_while(@"a phone's player", 1.2, 20, 600);
  stream_toggle(NULL), whole_while(@"a phone's player as it stops", 1, 20, 600), stream_toggle(NULL), run(1);
  ui_player(1), whole_while(@"a phone's words", 1, 20, 200), ui_player(0), run(1);
  stream_next(NULL), whole_while(@"the next song", 1.5, 20, 600);
  printf("covers: %d places looked at, %d missing\n", pieces, missing_);
  return missing_ > 0 || pieces < 1024;
}

// The edges of things, at the screen's own pixels and, with FINE=4, at so many times as many: what the first lacks of the second is aliasing.
static void edges(void) {
  float fine = getenv("FINE") ? atof(getenv("FINE")) : 1;
  screen(true, 1440, 900, 2 * fine);
  fake_play(9, 2, 63000), stream_toggle(NULL);
  settled(@"wall");
  app.pointer(400, 260), settled(@"hover"), app.pointer(-1, -1), run(1);
  stream_toggle(NULL);
  const StreamPlayer *p = stream_player(NULL);
  open_album_of(p->track), settled(@"page"), stream_release(p);
  app.key(27, false), run(1), look();
  ui_player(0), settled(@"player");
  touch_named("Moving colours"), settled(@"colours"), touch_named("Moving colours");
  ui_player(-1), run(1), ui_show(playlist(1)), settled(@"playlist");
  screen(false, 402, 874, 3 * fine);
  settled(@"phone-wall");
  ui_player(0), settled(@"phone-player");
}
// The records of what was pressed in a colour.
static void records(void) {
  static const int which[] = {0, 1, 2, 11, 12, 15, 16, 17, 20, 22, 25, 27};
  screen(true, 1200, 760, 2);
  for (int i = 0; i < 12; i++) {
    fake_play(which[i], 1, 30000);
    look();
    ui_player(0);
    run(1.5);
    settled([NSString stringWithFormat:@"r%02d", i]);
  }
}

// What moves, every few hundredths of a second.
static void film(NSString *name, double each, int n) {
  for (int i = 0; i < n; i++) {
    run(each);
    save([NSString stringWithFormat:@"%@-%02d", name, i]);
  }
}
static void record_films(void) {                                // it comes out as it plays, stays in its sleeve as that leaves, and goes back in when it stops
  screen(false, 402, 874, 3);
  fake_play(5, 1, 20000);
  stream_toggle(NULL);
  look(), run(.5), look();
  ui_player(0), run(1.5), look();
  stream_toggle(NULL);
  film(@"record-out", .1, 6);
  run(1), look();
  stream_next(NULL);
  film(@"record-next", .07, 6);
}
static void films(void) {
  record_films();
  screen(false, 402, 874, 3);
  fake_play(22, 4, 75000);
  look();
  run(1.5);
  save(@"warm");
  look();
  tap(200, 330);
  film(@"open", .055, 8);
  run(1);
  look();
  drag(200, 200, 0, 260, false);
  film(@"pulled", .01, 1);
  app.touch(AZ_UP, 200, 460, now);
  film(@"back", .055, 6);
  run(1);
  app.wheel(AZ_NOTCH, 0, 40, 200, 400);
  film(@"flick", .06, 4);
  run(2);
  look();
  ui_player(0);
  film(@"player", .055, 8);
  run(1);
  ui_player(1);
  film(@"lyrics", .06, 5);
  ui_player(-1);
  run(1);
  screen(true, 1440, 900, 2);
  fake_play(9, 2, 63000);
  look();
  run(1.5);
  app.pointer(640, 420);
  film(@"hover", .05, 6);
  look();
  tap(640, 420);
  film(@"window-open", .055, 8);
}

// How a phone's screens go into each other: each flow a row of pictures, a sixteenth of a second apart.
static void hold_down(float x, float y) {
  look();
  app.touch(AZ_TOUCH, x, y, now);
}
static void flows(void) {
  enum { EACH = 10 };
  const double T = 1 / 20.0;
  screen(false, 402, 874, 3);
  fake_play(22, 4, 75000);
  look();
  run(1.5);
  hold_down(200, 330), film(@"a-press", .04, 4), app.touch(AZ_UP, 200, 330, now), film(@"a-press-open", T, EACH - 4);
  run(1), look();
  tap(200, 700), film(@"b-row", T, EACH), run(1), look();
  app.touch(AZ_TOUCH, 200, 200, now);                        // held by a finger, further and further, and let go
  for (int i = 0; i < 6; i++) {
    for (int k = 1; k <= 4; k++) app.touch(AZ_MOVE, 200 + (i * 4 + k) * 3, 200 + (i * 4 + k) * 12, now), run(.01);
    save([NSString stringWithFormat:@"c-close-%02d", i]);
  }
  app.touch(AZ_UP, 272, 488, now);
  for (int i = 6; i < 11; i++) run(T), save([NSString stringWithFormat:@"c-close-%02d", i]);
  run(1), look();
  tap(150, 88), film(@"d-search", T, EACH), run(1), look();
  typed("ty"), film(@"e-results", T, EACH), run(1), look();
  tap(200, 200), film(@"f-artist", T, EACH), run(1), look();
  app.wheel(AZ_FINGERS, 0, 700, 200, 400), run(1), look(), save(@"f-artist-down");
  tap(110, 420), film(@"g-release", T, EACH), run(1), look();
  drag(200, 200, 0, 300, true), film(@"h-back", T, EACH), run(1), look();
  tap(150, 812), film(@"i-player", T, EACH), run(1), look();
  tap(42, 814), film(@"j-lyrics", T, EACH), run(1), look();
  tap(360, 814), film(@"k-queue", T, EACH), run(1), look();
  tap(360, 814), film(@"l-cover", T, EACH), run(1), look();
  tap(280, 720), film(@"m-next", T, EACH), run(1), look();
  tap(201, 720), film(@"n-pause", T, EACH), run(1), look();
  tap(280, 814), film(@"o-more", T, EACH), run(1), look();
  tap(200, 200), film(@"p-more-away", T, EACH), run(1), look();
  app.touch(AZ_TOUCH, 200, 300, now);
  for (int i = 0; i < 5; i++) {
    for (int k = 1; k <= 4; k++) app.touch(AZ_MOVE, 200, 300 + (i * 4 + k) * 12, now), run(.01);
    save([NSString stringWithFormat:@"q-player-close-%02d", i]);
  }
  app.touch(AZ_UP, 200, 540, now);
  for (int i = 5; i < 11; i++) run(T), save([NSString stringWithFormat:@"q-player-close-%02d", i]);
  run(1), look();
  ui_back(), run(1), ui_back(), run(1), look();
  ui_settings(""), film(@"r-settings", T, EACH), run(1), look();
  tap(200, 280), film(@"s-settings-page", T, EACH), run(1), look();
  drag(200, 200, 0, 300, true), film(@"t-settings-back", T, EACH), run(1), look();
}

static void large(void) {                                     // the largest text, on the screens that hold the most
  screen(false, 320, 695, 3);
  fake_play(22, 4, 75000);
  settled(@"1-wall");
  ui_show(playlist(1)), settled(@"2-list");
  ui_player(0), settled(@"3-player");
  ui_player(1), settled(@"4-lyrics");
  ui_player(2), settled(@"5-queue");
  ui_player(-1), run(1), ui_settings(""), settled(@"6-settings");
  ui_settings("Spotify"), settled(@"7-spotify");
  app.key(27, false), run(1), app.key(27, false), run(1), look();
  app.secondary(150, 420), settled(@"8-choices");
}
static void window_ways(void) {                               // what only a window has
  screen(true, 1280, 800, 2);
  fake_play(9, 2, 63000);
  look(), run(1), look();
  ui_show(playlist(1)), run(1), ui_beside(2), run(1), look();
  int n;
  const AzHot *all = az_hots(&n);
  AzRect r = {};
  for (int i = 0; i < n; i++)
    if (all[i].what == 5 && all[i].n == 2) r = all[i].r;      // H_ROW
  app.touch(AZ_TOUCH, r.x + 200, r.y + 20, now);
  for (int i = 1; i <= 10; i++) run(.02), app.touch(AZ_MOVE, r.x + 200 + i * 2, r.y + 20 + i * 9, now), look();
  save(@"y1-moved");
  for (int i = 1; i <= 10; i++) run(.02), app.touch(AZ_MOVE, r.x + 220 + (1100 - r.x - 220) * i / 10, r.y + 110, now), look();
  save(@"y2-to-queue");
  app.touch(AZ_GONE, 1100, 300, now), run(1);
  ui_beside(2), run(1), look();
  app.wheel(AZ_FINGERS, 0, 500, 900, 400), run(.05), app.wheel(AZ_LIFTED, 0, 0, 900, 400), run(.05), look();
  save(@"y3-bar");
  app.pointer(640 - 116, 800 - 38), run(.2), look(), run(.8), look();
  save(@"y4-tip");
  app.secondary(900, 300), run(.6), look();
  save(@"y5-menu");
  app.key(27, false), run(.5), app.key(27, false), run(1), look();
  ui_search("ty"), run(1), look();
  app.wheel(AZ_FINGERS, 0, 60, 640, 400), app.wheel(AZ_LIFTED, 0, 0, 640, 400), run(.3), look();
  save(@"y6-filters");
  app.key(27, false), app.key(27, false), run(1), look();
  screen(true, 900, 600, 2);
  fake_play(12, 3, 63000);
  ui_show(&(StreamItem){.id = stream_id("spotify:artist:Tyler, The Creator"), .kind = STREAM_ARTIST, .source = STREAM_SPOTIFY, .title = "Tyler, The Creator", .subtitle = "Artist", .art = ""}), run(1.5), look();
  save(@"y7-small");
  app.key(27, false), run(1), ui_show(playlist(3)), run(1.5), look();
  save(@"y8-small-list");
}
static void menus(void) {                                     // the parts that are the engine's
  for (int wide = 1; wide >= 0; wide--) {
    screen(wide, wide ? 1040 : 402, wide ? 760 : 874, wide ? 2 : 3);
    fake_play(9, 2, 63000);
    look(), run(1), look();
    NSString *w = wide ? @"mac" : @"phone";
    ui_settings(""), run(1), look(), save([w stringByAppendingString:@"-1"]);
    touch_named("Spotify"), run(1), look();
    if (wide) app.key('\t', false), run(.3), look(), app.key('d', false), run(.3), look();
    save([w stringByAppendingString:@"-2"]);
    app.key(27, false), run(1), look();
    if (wide) app.wheel(AZ_FINGERS, 0, 130, 520, 400), run(.02), look(), app.wheel(AZ_LIFTED, 0, 0, 520, 400), run(.05), look();
    else drag(200, 600, 0, -190, true), run(.3), look();
    save([w stringByAppendingString:@"-3"]);
    ui_settings("Last.fm"), run(1), look(), save([w stringByAppendingString:@"-4"]);
    app.key(27, false), app.key(27, false), run(1), look();
    ui_show(playlist(1)), run(1.5), look();
    if (wide) app.pointer(700, 300), app.secondary(700, 300);
    else touch_named("More");
    run(1), look(), save([w stringByAppendingString:@"-5"]);
    touch_named("Sort"), run(1), look(), save([w stringByAppendingString:@"-6"]);
    app.key(27, false), run(1), look(), app.key(27, false), run(1), look();
    if (wide) app.pointer(-1, -1), app.key('\t', false), run(.2), look(), app.key('\t', false), run(.2), look(), save(@"mac-7");
  }
}
static void window_flows(void) {
  enum { EACH = 8 };
  const double T = 1 / 20.0;
  screen(true, 1280, 800, 1);
  fake_play(9, 2, 63000);
  look();
  run(1.5);
  app.pointer(640, 420), run(.5), look();
  tap(640, 420), film(@"a-open", T, EACH), run(1), look();
  app.key(27, false), film(@"b-back", T, EACH), run(1), look();
  tap(640, 26), film(@"c-search", T, EACH), run(1), look();
  typed("ty"), film(@"d-results", T, EACH), run(1), look();
  tap(640, 125), film(@"e-artist", T, EACH), run(1), look();
  app.key(27, false), film(@"f-artist-back", T, EACH), run(1), look();
  app.key(27, false), run(1), app.key(27, false), film(@"g-search-away", T, EACH), run(1), look();
  tap(40, 770), film(@"h-player", T, EACH), run(1), look();
  touch_named("Lyrics"), film(@"i-lyrics", T, EACH), run(1), look();
  touch_named("Queue"), film(@"j-queue", T, EACH), run(1), look();
  touch_named("Next"), film(@"k-next", T, EACH), run(1), look();
  app.key(27, false), film(@"l-player-away", T, EACH), run(1), look();
  touch_named("Queue"), film(@"m-beside", T, EACH), run(1), look();
  app.key(27, false), run(1), look();
  ui_settings(""), film(@"n-settings", T, EACH), run(1), look();
}

// ---- what a frame costs

static int by_size(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}
static double worst_p95;
// AREA=1: how many times over each kind of shape covers the screen, and what covers most of it.
static void areas(AzOut o) {
  static const char *const kinds[] = {"fill", "shadow", "image", "glyph", "glass", "scene", "edge", "wave"};
  double all[8] = {}, clipped[8] = {}, screen = W * K * H * K;
  int n[8] = {};
  for (int i = 0; i < o.shape_count; i++) {
    const Shape *s = o.shapes + i;
    float grow = s->p.w > 0 ? s->p.w : 1, w = (s->rect.z + grow) * fabsf(s->turn.x), h = (s->rect.w + grow) * fabsf(s->turn.w);
    float x0 = fmaxf(s->rect.x - w, 0), x1 = fminf(s->rect.x + w, W * K), y0 = fmaxf(s->rect.y - h, 0), y1 = fminf(s->rect.y + h, H * K);
    double a = fmaxf(x1 - x0, 0) * fmaxf(y1 - y0, 0) / screen;
    x0 = fmaxf(x0, s->clip.x), x1 = fminf(x1, s->clip.z), y0 = fmaxf(y0, s->clip.y), y1 = fminf(y1, s->clip.w);
    double c = fmaxf(x1 - x0, 0) * fmaxf(y1 - y0, 0) / screen;
    all[s->id[0]] += a, clipped[s->id[0]] += c, n[s->id[0]]++;
    if (a > .2) printf("    %s %.2f, seen %.2f, alpha %.2f\n", kinds[s->id[0]], a, c, s->c0.a);
  }
  for (int k = 0; k < 8; k++)
    if (n[k]) printf("  %s %d: %.2f (%.2f)", kinds[k], n[k], all[k], clipped[k]);
  puts("");
}
// What a frame costs the GPU at full speed. A lone one says little: with so little to do the GPU slows its clock, by three times. So every
// eighth is drawn again and again without a rest, and it costs what lies between the end of one and of the next.
static void bench(const char *name, int n, void (^each)(int i)) {
  enum { BURST = 16, EVERY = 8, KINDS = 4 };
  static const char *const kinds[KINDS] = {"scene", "shapes", "blur", "wash"};
  static double gpus[1024], cpus[1024], of[KINDS][1024];
  static const char *only;
  if (!only) only = getenv("ONLY") ?: "";
  id<MTLTexture> t = target(MTLStorageModePrivate);
  bool counts = strstr(name, only);
  int m = 0;
  for (int i = -8; i < n; i++) @autoreleasepool {
    if (i >= 0) each(i);
    double began = CACurrentMediaTime();
    fake_now = now += 1 / 120.0;
    app.step(1 / 120.f, now);
    AzOut o = frame();
    double cpu = CACurrentMediaTime() - began;
    int times = i >= 0 && counts && i % EVERY == EVERY / 2 ? BURST : 1;
    id<MTLCommandBuffer> all[BURST];
    for (int k = 0; k < times; k++) {
      double from = CACurrentMediaTime();
      az_gpu_free(gpu, 1);
      if (!k) from = CACurrentMediaTime();
      all[k] = [queue commandBuffer];
      az_gpu_draw(gpu, all[k], o, t);
      [all[k] commit];
      if (!k) cpu += CACurrentMediaTime() - from;
    }
    [all[times - 1] waitUntilCompleted];
    if (counts && i == n / 5 && getenv("AREA")) printf("%s\n", name), areas(o);
    if (i >= 0) cpus[i] = cpu * 1e3;
    if (times == 1) continue;
    double gaps[BURST];
    for (int k = 1; k < BURST; k++) gaps[k - 1] = (all[k].GPUEndTime - all[k - 1].GPUEndTime) * 1e3;
    qsort(gaps, BURST - 1, sizeof *gaps, by_size);
    gpus[m] = gaps[BURST / 4];                                // the quicker ones: what else is on the GPU only adds
    AzPass p[64];
    for (int j = 0; j < KINDS; j++) of[j][m] = 0;
    for (int j = az_gpu_passes(p, 64); j--;)
      for (int q = 0; q < KINDS; q++)
        if (!strcmp(p[j].name, kinds[q])) of[q][m] += p[j].vertex + p[j].fragment;
    m++;
  }
  if (!counts) return;
  qsort(gpus, m, sizeof *gpus, by_size);
  qsort(cpus, n, sizeof *cpus, by_size);
  worst_p95 = MAX(worst_p95, gpus[m - 1]);
  printf("%-22s gpu %5.2f  worst %5.2f    cpu %5.2f  p95 %5.2f  max %5.2f", name, gpus[m / 2], gpus[m - 1], cpus[n / 2], cpus[n * 95 / 100], cpus[n - 1]);
  if (getenv("PASSES"))
    for (int q = 0; q < KINDS; q++) {
      qsort(of[q], m, sizeof(double), by_size);
      printf("   %s %.2f", kinds[q], of[q][m / 2]);
    }
  puts("");
}
static void benches(void) {
  if (getenv("PASSES")) az_gpu_watch(dev);
  printf("Mac, 3840 x 2100                                       ms\n");
  screen(true, 1920, 1050, 2);
  fake_play(9, 2, 63000);
  look();
  run(1);
  bench("wall scrolls", 180, ^(int i) { app.wheel(AZ_FINGERS, 0, i < 90 ? 16 : -16, 900, 300); });
  bench("wall zooms", 90, ^(int i) { app.pinch(i ? i == 89 ? AZ_UP : AZ_MOVE : AZ_TOUCH, 1 - i * .005f, 900, 400); });
  bench("mouse over covers", 60, ^(int i) { app.pointer(600 + i * 4, 300); });
  bench("search opens", 90, ^(int i) { if (!i) app.key('?', false), typed("ty"); });
  bench("search scrolls", 90, ^(int i) { app.wheel(AZ_FINGERS, 0, 8, 900, 500); (void)i; });
  app.key(27, false);
  bench("player opens", 90, ^(int i) { if (!i) ui_player(0); });
  bench("player", 60, ^(int i) { (void)i; });
  bench("lyrics", 120, ^(int i) { if (!i) ui_player(1); });
  printf("iPhone's screen, 1206 x 2622, on this Mac\n");
  screen(false, 402, 874, 3);
  look();
  run(1);
  bench("wall scrolls", 180, ^(int i) { app.wheel(AZ_FINGERS, 0, i < 90 ? 16 : -16, 200, 400); });
  bench("wall zooms", 90, ^(int i) { app.pinch(i ? i == 89 ? AZ_UP : AZ_MOVE : AZ_TOUCH, 1 - i * .006f, 200, 400); });
  run(1), look();
  bench("album opens", 90, ^(int i) { if (!i) tap(200, 300); });
  bench("album scrolls", 90, ^(int i) { app.wheel(AZ_FINGERS, 0, 8, 200, 400); (void)i; });
  bench("album closes", 60, ^(int i) { if (!i) app.key(27, false); });
  bench("player opens", 90, ^(int i) { if (!i) ui_player(0); });
  bench("player", 60, ^(int i) { (void)i; });
  bench("lyrics", 120, ^(int i) { if (!i) ui_player(1); });
  static const char *long_[6] = {"沈むように溶けてゆくように二人だけの空が広がる夜に", "그대를 사랑하는 마음이 봄날처럼 따뜻하게 피어나요", "نسم علينا الهوا من مفرق الوادي يا هوا دخل الهوا خدني على بلادي", "เพลงนี้มีชื่อยาวมากจนไม่มีที่พอให้เขียนทั้งหมดในบรรทัดเดียว", "लग जा गले कि फिर ये हसीं रात हो न हो", "and then one that is long enough to have to go on to a second line"};
  ui_player(-1);
  run(1);
  fake_words = long_;
  fake_lines = 1000;
  bench("1000 lines, 6 scripts", 120, ^(int i) { if (!i) ui_player(1); });
  fake_words = NULL;
  fake_lines = 40;
}

// ---- in a window that nobody sees: how steadily frames come, on the screen it is on

static void window(void) {
  [NSApplication sharedApplication].activationPolicy = NSApplicationActivationPolicyProhibited;
  NSScreen *s = NSScreen.screens.firstObject;
  NSWindow *w = [[NSWindow alloc] initWithContentRect:s.visibleFrame styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
  w.alphaValue = 0;
  w.ignoresMouseEvents = YES;
  behind = true;
  screen(true, w.frame.size.width, w.frame.size.height, s.backingScaleFactor);
  fake_play(9, 2, 63000);
  AzView *v = [[AzView alloc] initWithApp:app gpu:gpu device:dev];
  w.contentView = v;
  [w orderFrontRegardless];
  void (^wait)(double) = ^(double t) { [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:t]]; };
  wait(1.5);
  az_pace();
  void (^tell)(const char *) = ^(const char *what) {
    AzPace p = az_pace();
    printf("%-16s %4d frames, %d late   cpu %.2f, worst %.2f   gpu %.2f, worst %.2f ms\n", what, p.frames, p.late, p.cpu_ms, p.cpu_worst_ms, p.gpu_ms, p.gpu_worst_ms);
  };
  printf("%.0f x %.0f at %ld Hz\n", w.frame.size.width * s.backingScaleFactor, w.frame.size.height * s.backingScaleFactor, (long)s.maximumFramesPerSecond);
  for (int i = 0; i < 250; i++) {
    az_lock();
    app.wheel(AZ_FINGERS, 0, i < 125 ? 12 : -12, 900, 300);
    az_unlock();
    az_wake();
    wait(.008);
  }
  tell("wall scrolls");
  for (int i = 0; i < 4; i++) {
    az_lock();
    ui_player(i % 2 ? -1 : 1);
    az_unlock();
    az_wake();
    wait(.7);
  }
  tell("player, in, out");
  stream_toggle(NULL);
  wait(1.5);
  az_pace();
  wait(2);
  tell("standing still");
  stream_toggle(NULL);
  az_wake();
  wait(.5);
  az_pace();
  wait(2);
  tell("only playing");
}

// ---- what went wrong once

extern StreamId pasting;
static int wrong;
#define SO(what) ((what) ? (void)0 : (void)(wrong++, printf("%s:%d: %s: not so (did: %s)\n", __func__, __LINE__, #what, fake_did)))
static void anew(bool wide, float w, float h) {
  screen(wide, w, h, wide ? 2 : 3);
  fake_play(9, 2, 63000);
  fake_did[0] = 0;
  frame();
  run(1);
  frame();
}
static const AzHot *named(const char *name) {
  frame();
  int n;
  const AzHot *all = az_hots(&n);
  for (int i = n; i--;)
    if (all[i].label && !strcmp(all[i].label, name)) return all + i;
  printf("nothing here is called %s\n", name);
  wrong++;
  return all;
}
static void press(const char *name) {
  AzRect r = named(name)->r;
  tap(r.x + r.w / 2, r.y + r.h / 2);
}
static void what_is_out_of_sight_cant_be_touched(void) {
  anew(true, 900, 600);
  press("IGOR");
  run(1);
  AzRect row = named("EARFQUAKE")->r;
  app.secondary(row.x + 40, row.y + 10);
  run(1);
  press("Add to playlist");
  run(1);
  int n;
  frame();
  const AzHot *all = az_hots(&n), *last = NULL, *first = NULL;
  for (int i = 0; i < n; i++)
    if (all[i].what == all[n - 1].what) first = first ?: all + i, last = all + i;
  float foot = last->r.y + last->r.h, x = first->r.x + 40;
  tap(x, foot + 20);                                         // under the box
  run(1);
  SO(!strstr(fake_did, "add"));
  SO(!az_choices_are_open());
}
static void a_choice_is_made_once(void) {
  anew(true, 1280, 800);
  press("IGOR");
  run(1);
  AzRect row = named("EARFQUAKE")->r;
  app.secondary(row.x + 40, row.y + 10);
  run(1);
  fake_did[0] = 0;
  AzRect r = named("Play next")->r;
  tap(r.x + 40, r.y + 10);
  run(.05);
  frame();
  tap(r.x + 40, r.y + 10);
  run(.5);
  SO(!strcmp(fake_did, "next "));
}
static void a_row_in_the_hand_stays_its_own_song(void) {
  anew(true, 1280, 800);
  ui_player(2);
  run(1);
  const StreamQueue *q = stream_queue(NULL);
  uint64_t key = q->context[0].key;
  uint32_t before = q->up_next_count;
  stream_release(q);
  int n, seen = 0;
  frame();
  const AzHot *all = az_hots(&n);
  AzRect r = {};
  for (int i = 0; i < n; i++)
    if (all[i].label && !strcmp(all[i].label, "Move") && seen++ == (int)before) r = all[i].r;
  float x = r.x + r.w / 2, y = r.y + r.h / 2;
  app.touch(AZ_TOUCH, x, y, now);
  run(.1);
  app.touch(AZ_MOVE, x, y + 90, now);
  frame();
  stream_next(NULL);                                         // the song before it is over
  run(.1);
  frame();
  app.touch(AZ_MOVE, x, y + 130, now);
  frame();
  fake_moved = key;
  app.touch(AZ_UP, x, y + 130, now);
  SO(fake_moved == key);
}
static void a_record_in_the_hand_leaves_the_next_song_alone(void) {
  anew(true, 1280, 800);
  ui_player(0);
  run(1);
  AzRect r = named("Record")->r;
  float x = r.x + r.w * .7f, y = r.y + r.h / 2;
  app.touch(AZ_TOUCH, x, y, now);
  for (int i = 1; i < 6; i++) app.touch(AZ_MOVE, x - i * 6, y + i * 18, now), run(.02);
  stream_next(NULL);
  run(.1);
  frame();
  fake_did[0] = 0;
  app.touch(AZ_MOVE, x - 50, y + 120, now);
  app.touch(AZ_UP, x - 50, y + 120, now);
  SO(!strstr(fake_did, "seek"));
  run(1);
  frame();
  app.touch(AZ_TOUCH, x, y, now);                            // and the next time it can be turned again
  for (int i = 1; i < 6; i++) app.touch(AZ_MOVE, x - i * 6, y + i * 18, now), run(.02);
  app.touch(AZ_UP, x - 30, y + 90, now);
  SO(!strcmp(fake_did, "seek "));
}
static void a_search_is_seen_when_it_is_typed_in(void) {
  anew(true, 1280, 800);
  press("IGOR");
  run(1);
  press("Tyler, The Creator");
  run(1);
  SO(pages_open() == 2);
  app.key('?', false);
  run(1);
  SO(pages_open() == 0 && search_on());
  typed("ty");
  run(.2);
  ui_player(0);
  run(1);
  fake_did[0] = 0;
  app.key('\n', false);
  app.key('r', false);
  SO(!strcmp(fake_did, "seek ") && player_is_open());
}
static void the_bar_opens_wherever_it_is_touched(void) {
  anew(false, 402, 874);
  AzRect r = named("Now playing")->r;
  tap(200, r.y + 3);
  run(.5);
  SO(player_is_open());
}
static void any_text_can_be_pasted(void) {
  anew(true, 1280, 800);
  pasting = stream_id("stream:playlist:1");
  char *text = strdup("soundtrack");
  ui_pasted(text);
  free(text);
  pasting = stream_id("stream:playlist:1");
  fake_did[0] = 0;
  ui_pasted("https://open.spotify.com/track/0123456789012345678901 spotify:track:0123456789012345678902");
  SO(!strcmp(fake_did, "add "));
}
// The nth thing of its kind: `like` is one of them.
static AzHot nth(int what, int k) {
  frame();
  int n;
  const AzHot *all = az_hots(&n);
  for (int i = 0; i < n; i++)
    if (all[i].what == what && all[i].n == k) return all[i];
  printf("there is no %d of %d\n", k, what);
  wrong++;
  return *all;
}
static void see(int playlist) {
  StreamItem it = fake_playlist(playlist);
  ui_show(&it);
  run(1);
}
static void a_row_is_only_taken_out_by_letting_go(void) {
  for (int how = 0; how < 3; how++) {
    anew(false, 402, 874);
    see(0);
    AzHot row = nth(H_ROW, 2);
    float x = row.r.x + row.r.w * .8f, y = row.r.y + row.r.h / 2;
    fake_removed = 0;
    app.touch(AZ_TOUCH, x, y, now);
    for (int i = 1; i <= 16; i++) app.touch(AZ_MOVE, x - i * 12, y, now), run(.02);
    if (how == 1) app.pinch(AZ_TOUCH, 1, x, y), app.pinch(AZ_UP, 1, x, y);
    if (how == 2) fake_lose(0), run(.1), frame();                   // under the finger there is another song now
    if (how != 1) app.touch(AZ_UP, x - 192, y, now);
    run(1);
    SO(fake_removed == (how == 0));
  }
}
static void a_song_in_the_hand_stays_under_the_finger(void) {
  anew(true, 1280, 900);
  see(1);
  page_feed()->editing = true;
  AzHot grip = nth(H_SONG_HELD, 4);
  float x = grip.r.x + grip.r.w / 2, y = grip.r.y + grip.r.h / 2, h = nth(H_SONG_HELD, 5).r.y - grip.r.y;
  const StreamRows *rows = page_feed()->rows;
  uint64_t key = rows->rows[4].key, after = rows->rows[8].key;   // two rows down it is where 6 was: before 7, and with the first gone one further
  app.touch(AZ_TOUCH, x, y, now);
  app.touch(AZ_MOVE, x, y + h * 2, now);
  frame();
  fake_lose(1);
  run(.1);
  frame();
  app.touch(AZ_UP, x, y + h * 2, now);
  SO(fake_moved == key);
  SO(fake_before == after);
}
static void many_songs_stay_picked(void) {
  anew(true, 1280, 900);
  see(11);
  app.key('a', true);
  fake_lose(11);
  run(.1);
  frame();
  SO(page_feed()->picked_n == 4192);
  picked_clear(page_feed());
}
static void return_opens_what_was_just_typed(void) {
  anew(true, 1280, 800);
  press("IGOR");
  run(1);
  app.key('?', false);
  typed("ty");
  run(.1);
  frame();
  app.key('\n', false);
  run(1);
  SO(page_is_open() || strstr(fake_did, "play"));
}
static void the_cover_seen_large_is_the_one_on_the_page(void) {
  anew(true, 1280, 800);
  see(3);
  SO(!strcmp(page_art(), page_feed()->rows->rows[0].track->art));
}
static void every_language_can_be_read(void) {
  static const char *arabic[6] = {"نسم علينا الهوا من مفرق الوادي", "يا هوا دخل الهوا خدني على بلادي", "نسم علينا الهوا من مفرق الوادي يا هوا دخل الهوا خدني على بلادي", "يا هوا يا هوا ياللي طاير بالهوا", "", "في منتورة طاقة وصورة"};
  const char *thai = "เพลงนี้มีชื่อยาวมากจนไม่มีที่พอให้เขียนทั้งหมดในบรรทัดเดียว", *japanese = "沈むように溶けてゆくように二人だけの空が広がる夜に";
  TextStyle t = {.size = 28, .weight = 700, .color = WHITE};
  anew(false, 402, 874);
  fake_words = arabic;
  ui_player(1);
  run(2);
  frame();
  SO(frame().atlas_dirty_to == 0);                           // there is room for all of it, and it stays
  named("Pause");
  for (int i = 0; i < 2; i++) {
    const char *s = i ? japanese : thai;
    int n = az_text_line(s, 200, t), all = (int)strlen(s);
    SO(n > 12 && n < all && (s[n] & 0xc0) != 0x80);
    char line[256];
    az_copy_text(line, n + 1, s);
    SO(az_text_width(line, t) <= 200);
    SO(az_text_width(s, within(t, 200)) > 120 && az_text_width(s, within(t, 200)) <= 201);
  }
  SO(az_text_from_right(arabic[0]) && !az_text_from_right("Oum Kalthoum") && !az_text_from_right(japanese));
  float first[2], whole = az_text_width(arabic[0], t);
  az_text_part(arabic[0], 0, 6, t, first);
  SO(first[1] > whole - 2 && first[0] > whole / 2);
  char cut[8];
  az_copy_text(cut, 6, arabic[0]);
  SO(strlen(cut) == 4);
  fake_duet("فيروز, أم كلثوم", "فيروز", "أم كلثوم");
  ui_player(0);
  run(1);
  SO(nth(H_WHO_ELSE, 0).r.x > nth(H_WHO_ELSE, 1).r.x);
  fake_words = NULL;
}
// Songs in other writing, to look at.
static void languages(void) {
  static const char *arabic[6] = {"نسم علينا الهوا من مفرق الوادي", "يا هوا دخل الهوا خدني على بلادي", "نسم علينا الهوا من مفرق الوادي يا هوا دخل الهوا خدني على بلادي", "يا هوا يا هوا ياللي طاير بالهوا", "", "في منتورة طاقة وصورة"};
  static const char *thai[6] = {"เพลงนี้มีชื่อยาวมากจนไม่มีที่พอให้เขียนทั้งหมดในบรรทัดเดียว", "沈むように溶けてゆくように二人だけの空が広がる夜に", "그대를 사랑하는 마음이 봄날처럼 따뜻하게 피어나요", "लग जा गले कि फिर ये हसीं रात हो न हो", "🔥 party 🇦🇺 mix 👩🏽‍🎤 2026", "Beyonce\u0301 & Björk"};
  for (int i = 0; i < 2; i++) {
    screen(false, 402, 874, 3);
    fake_play(9, 2, 63000);
    fake_words = i ? thai : arabic;
    fake_duet("فيروز, أم كلثوم", "فيروز", "أم كلثوم");
    ui_player(1);
    settled(i ? @"l2-lyrics" : @"l1-lyrics");
    ui_player(-1);
    run(1);
  }
  fake_words = NULL;
}
static void keys_are_for_the_page_that_stays(void) {
  anew(true, 1280, 900);
  see(1);
  see(2);
  app.key(27, false);
  run(.02);
  app.key('d', false);
  SO(page_keyed()->id == fake_playlist(1).id && page_keyed()->picked_n == 1);
  run(1);
  SO(pages_open() == 1);
  picked_clear(page_keyed());
  app.key(27, false);
  run(.02);
  app.key('?', false);
  run(1);
  SO(search_on());
  see(1);
  app.key(27, false);
  run(.02);
  app.key(27, false);
  SO(!search_on());
}
static void a_swipe_is_of_the_song_that_was_touched(void) {
  anew(false, 402, 874);
  see(0);
  AzHot row = nth(H_ROW, 2);
  float x = row.r.x + row.r.w * .8f, y = row.r.y + row.r.h / 2;
  fake_removed = 0;
  app.touch(AZ_TOUCH, x, y, now);
  fake_lose(0);
  frame();
  for (int i = 1; i <= 16; i++) app.touch(AZ_MOVE, x - i * 12, y, now), run(.02);
  app.touch(AZ_UP, x - 192, y, now);
  SO(!fake_removed);
}
static void a_flick_over_the_filters_leaves_the_song_alone(void) {
  anew(false, 402, 874);
  ui_search("ty");
  run(1);
  frame();
  AzRect r = named("Albums")->r;
  fake_did[0] = 0;
  StreamId was = stream_player(NULL)->track->id;
  float x = r.x + r.w / 2, y = r.y + r.h / 2;
  app.touch(AZ_TOUCH, x, y, now);
  for (int i = 1; i <= 8; i++) run(.01), app.touch(AZ_MOVE, x - i * 24, y, now);
  app.touch(AZ_UP, x - 192, y, now);
  SO(stream_player(NULL)->track->id == was);
  fake_held -= 2;
}
static void long_words_in_any_writing_cost_little(void) {
  static char lines[6][128];
  static const char *all[6];
  for (int i = 0; i < 6; i++) {
    char *to = lines[i];
    for (int k = 0; k < 24; k++) {
      int c = 0x4e00 + (i * 24 + k) * 37;
      *to++ = (char)(0xe0 | c >> 12), *to++ = (char)(0x80 | (c >> 6 & 63)), *to++ = (char)(0x80 | (c & 63));
    }
    all[i] = lines[i];
  }
  anew(false, 402, 874);
  fake_words = all;
  fake_lines = 1000;
  ui_player(1);
  run(2);
  frame();
  SO(frame().atlas_dirty_to == 0);
  named("Pause");
  fake_words = NULL;
  fake_lines = 40;
  TextStyle t = {.size = 28, .weight = 700, .color = WHITE};
  const char *both = "Supercalifragilisticexpialidocious日本語の歌詞がここに続く", *mixed = "hello حبيبي يا نور";
  SO(az_text_line(both, 346, t) < (int)strlen(both));
  char bad[600];
  memset(bad, 0x80, sizeof bad);
  bad[599] = 0;
  SO(az_text_line(bad, 100, t) > 0);
  AzSpan at[8];
  int n = az_text_spans(mixed, 0, 8, t, at, 8);              // "hello " and the first letter, which is at the far end
  SO(n == 2);
  float lit = 0;
  for (int i = 0; i < n; i++) lit += at[i].to - at[i].from;
  SO(lit < az_text_width(mixed, t) * .6f);
}
static void a_list_stands_still_under_a_finger(void) {
  anew(false, 402, 874);
  see(11);
  frame();
  AzScroll *s = page_scroll();
  for (int k = 0; k < 2; k++) {
    app.touch(AZ_TOUCH, 200, 600, now);                      // thrown
    for (int i = 1; i <= 8; i++) run(.01), app.touch(AZ_MOVE, 200, 600 - i * 24, now);
    app.touch(AZ_UP, 200, 408, now);
    run(.05);
    float at = s->at;
    SO(s->speed > 500);
    fake_did[0] = 0;
    app.touch(AZ_TOUCH, 200, 500, now);
    run(.2);
    SO(fabsf(s->at - at) < 1);
    if (k) {                                                 // dragged, held still, and let go
      for (int i = 1; i <= 8; i++) run(.01), app.touch(AZ_MOVE, 200, 500 - i * 24, now);
      at = s->at;
      run(.5);
      SO(fabsf(s->at - at) < 1);
    }
    app.touch(AZ_UP, 200, k ? 308 : 500, now);
    run(.3);
    SO(fabsf(s->at - at) < 1);
    SO(!strstr(fake_did, "play"));                           // it only stopped it
  }
}
static void up_scrolls_and_down_puts_away(void) {
  for (int k = 0; k < 6; k++) {
    anew(false, 402, 874);
    if (k < 2) see(11);
    else if (k < 4) ui_search("ty");
    else ui_player(2);
    run(1);
    frame();
    AzScroll *s = k < 2 ? page_scroll() : k < 4 ? search_scroll() : player_scroll();
    float up = k % 2 ? 1 : -1;
    drag(200, 400, 0, up * 240, true);
    SO(up > 0 || s->at > 100);
    run(1);
    SO((k < 2 ? pages_open() : k < 4 ? search_on() : player_is_open()) == (up < 0));
  }
}
static void the_name_at_the_top_takes_you_there(void) {
  anew(false, 402, 874);
  see(11);
  page_scroll()->at = 4000;
  frame();
  fake_did[0] = 0;
  tap(200, on.top + 22);
  run(3);
  SO(!strstr(fake_did, "play") && page_scroll()->at < 1);
}
static void a_finger_that_stops_stops_the_list(void) {
  anew(false, 402, 874);
  see(11);
  frame();
  app.touch(AZ_TOUCH, 200, 700, now);
  for (int i = 1; i <= 8; i++) run(.01), app.touch(AZ_MOVE, 200, 700 - i * 40, now);
  for (int i = 1; i <= 24; i++) run(.01), app.touch(AZ_MOVE, 200 + i, 380, now);
  float at = page_scroll()->at;
  app.touch(AZ_UP, 224, 380, now);
  run(1);
  SO(fabsf(page_scroll()->at - at) < 4);
  page_scroll()->at = 4000;
  page_scroll()->speed = 3000;
  frame();
  tap(200, on.top + 22);                                     // its name isn't on the list that rolls
  run(3);
  SO(page_scroll()->at < 1);
  app.touch(AZ_TOUCH, 200, 200, now);                        // the library closes under a finger that pulls
  for (int i = 1; i <= 4; i++) run(.01), app.touch(AZ_MOVE, 200, 200 + i * 40, now);
  anew(false, 402, 874);
  see(11);
  frame();
  drag(200, 600, 0, -240, true);
  SO(page_scroll()->at > 100);
}
static void a_carried_song_goes_with_the_list(void) {
  anew(true, 1280, 900);
  see(11);
  page_feed()->editing = true;
  AzHot h = nth(H_SONG_HELD, 4);
  float x = h.r.x + h.r.w / 2, y = h.r.y + h.r.h / 2;
  uint64_t after = page_feed()->rows->rows[4 + 5 + 1].key;
  app.touch(AZ_TOUCH, x, y, now);
  app.touch(AZ_MOVE, x, y + 12, now);                         // with a mouse it is pulled
  app.touch(AZ_MOVE, x, y + 1, now);
  page_scroll()->at += h.r.h * 5;
  frame();
  fake_before = 0;
  app.touch(AZ_UP, x, y + 1, now);
  SO(fake_before == after);
  frame();
  app.touch(AZ_TOUCH, x, y, now);
  app.touch(AZ_MOVE, x, y + 12, now);                         // with a mouse it is pulled
  app.touch(AZ_MOVE, x, y + 1, now);
  page_scroll()->at += 4000;                                 // its own place is long out of sight
  run(.01);
  frame();
  int n, seen = 0;
  const AzHot *all = az_hots(&n);
  int hand = song_in_hand(page_feed());
  for (int i = 0; i < n; i++) seen += all[i].what == H_SONG_HELD && all[i].n == hand && fabsf(all[i].r.y + all[i].r.h / 2 - y) < 4;
  SO(seen);
  app.touch(AZ_GONE, x, y, now);
}
static void a_menu_goes_with_its_library(void) {
  anew(true, 1280, 900);
  AzRect r = named("IGOR")->r;
  app.secondary(r.x + 40, r.y + 40);
  run(.5);
  SO(az_choices_are_open());
  anew(true, 1280, 900);
  SO(!az_choices_are_open());
}
static void a_tap_is_of_what_was_touched(void) {
  anew(true, 1280, 900);
  see(1);
  page_feed()->editing = true;
  frame();
  AzHot out = nth(H_SONG_OUT, 3);
  float x = out.r.x + out.r.w / 2, y = out.r.y + out.r.h / 2;
  fake_removed = 0;
  app.touch(AZ_TOUCH, x, y, now);
  fake_lose(1);
  frame();
  app.touch(AZ_UP, x, y, now);
  SO(!fake_removed);
  tap(x, y);
  SO(fake_removed == 1);
  fake_did[0] = 0;
  AzHot next = named("Next")[0];                              // held long, a button is still a button
  app.touch(AZ_TOUCH, next.r.x + next.r.w / 2, next.r.y + next.r.h / 2, now);
  StreamId was = stream_player(NULL)->track->id;
  run(.6);
  app.touch(AZ_UP, next.r.x + next.r.w / 2, next.r.y + next.r.h / 2, now);
  SO(stream_player(NULL)->track->id != was);
  fake_held -= 2;
}
static void songs_are_moved_in_their_own_order_only(void) {
  anew(true, 1280, 900);
  see(1);
  page_feed()->editing = true;
  sort_feed(page_feed(), STREAM_BY_TITLE);
  SO(!page_feed()->editing);
  page_feed()->editing = true;
  feed_find(page_feed(), "ni");
  SO(!page_feed()->editing);
  char longer[256];
  for (int i = 0; i < 80; i++) memcpy(longer + i * 3, "夜", 3);
  longer[240] = 0;
  feed_find(page_feed(), longer);
  SO(strlen(page_feed()->find) % 3 == 0);
}
static void nothing_is_left_of_a_library_that_is_closed(void) {
  for (int k = 0; k < 2; k++) {
    anew(true, 1280, 900);
    see(1);
    page_feed()->editing = true;
    AzHot h = k ? named("Position")[0] : nth(H_SONG_HELD, 4);
    float x = h.r.x + h.r.w / 2, y = h.r.y + h.r.h / 2;
    app.touch(AZ_TOUCH, x, y, now);
    app.touch(AZ_MOVE, x + 30, y + 90, now);
    frame();
    anew(true, 1280, 900);
    SO(!scrubbing());
    see(1);
    stream_toggle(NULL);
    run(4);
    SO(!app.step(1 / 120.f, now));
  }
}
static void a_pinch_ends_whatever_opens(void) {
  anew(true, 1280, 900);
  stream_toggle(NULL);
  app.pinch(AZ_TOUCH, 1, 600, 400);
  app.pinch(AZ_MOVE, 1.2f, 600, 400);
  app.key('?', false);
  app.pinch(AZ_UP, 1.2f, 600, 400);
  az_type_end();
  run(5);
  SO(!app.step(1 / 120.f, now));
}
static void only_what_is_pointed_at_is_opened(void) {
  anew(true, 1280, 900);
  AzRect r = named("IGOR")->r;
  app.pointer(r.x + r.w / 2, r.y + r.h / 2);
  run(.3);
  app.pointer(-1, -1);
  run(.3);
  app.key('\n', false);
  SO(!pages_open());
  app.key('d', false);
  run(.3);
  app.pointer(2, 450);                                       // into the margin
  run(.1);
  app.key('\n', false);
  SO(!pages_open());
  app.key('d', false);
  app.key('\n', false);
  SO(pages_open() == 1);
}
static void a_search_asked_for_again_keeps_its_words(void) {
  anew(true, 1280, 900);
  app.key('?', false);
  typed("ty");
  ui_search("");
  SO(!strcmp(az_typed(), "ty"));
}
static void a_playlist_that_is_deleted_has_no_page(void) {
  anew(true, 1280, 900);
  see(1);
  page_gone(fake_playlist(1).id);
  run(1);
  SO(!pages_open());
}
static void the_caret_is_where_it_is(void) {
  anew(true, 1280, 900);
  app.key('?', false);
  typed("tyler");
  frame();
  float end = az_caret_at().x;
  az_text_selected(0, 0);
  frame();
  float start = az_caret_at().x;
  az_text_selected(2, 2);
  frame();
  float in = az_caret_at().x;
  SO(start < in && in < end && end - start > 20);
  typed("نسم علينا");
  frame();
  end = az_caret_at().x;
  az_text_selected(0, 0);
  frame();
  SO(az_caret_at().x > end + 20);                            // it begins at the right
  az_text_selected(3, 900);
  frame();
  char longer[300];
  memset(longer, 'w', 250);
  longer[250] = 0;
  typed(longer);
  frame();
  SO(az_caret_at().x < 900);
  az_type("secret", "abcd", true);
  TextStyle t = {.size = 16, .weight = 450, .color = WHITE};
  float at[3];
  for (int i = 0; i < 3; i++) {
    az_text_selected(i * 2, i * 2);
    az_begin(1280, 900, 2, now);
    az_field(100, 100, "••••", t);
    at[i] = az_caret_at().x;
    az_end();
  }
  SO(at[0] < at[1] && at[1] < at[2]);
  az_type("mixed", "abc שלום def", false);
  for (int i = 0; i < 3; i++) {
    az_text_selected(6 + i * 2, 6 + i * 2);
    az_begin(1280, 900, 2, now);
    az_field(100, 100, "abc שלום def", t);
    at[i] = az_caret_at().x;
    az_end();
  }
  SO(at[0] > at[1] && at[1] > at[2]);
  az_type("joined", "abc سلام x", false);                    // two letters that are written as one
  for (int k = 6; k <= 12; k += 2) {
    az_text_selected(k, k);
    az_begin(1280, 900, 2, now);
    az_field(100, 100, "abc سلام x", t);
    SO(az_caret_at().x > 110);
    az_end();
  }

  az_type_end();
}
static void a_page_goes_with_the_finger(void) {
  anew(false, 402, 874);
  AzRect r = named("IGOR")->r;
  float x = r.x + r.w / 2, y = r.y + r.h / 2;
  tap(x, y);
  run(1.5);
  frame();
  SO(page_in(0) == 1 && page_over(0) == 1);
  app.touch(AZ_TOUCH, 200, 200, now);
  for (int i = 1; i <= 10; i++) run(.01), app.touch(AZ_MOVE, 200, 200 + i * 9, now);
  run(.3);
  frame();
  SO(page_over(0) < 1 && page_over(0) > .6f);
  app.touch(AZ_UP, 200, 290, now);                            // not far enough: it comes back
  run(1.5);
  frame();
  SO(pages_open() == 1 && page_over(0) == 1);
  app.touch(AZ_TOUCH, 200, 200, now);
  for (int i = 1; i <= 10; i++) run(.01), app.touch(AZ_MOVE, 200 + i * 6, 200 + i * 20, now);
  app.touch(AZ_UP, 260, 400, now);
  run(.05);
  frame();
  SO(nth(H_ITEM, 4).r.w > 20);                               // on its way back the wall is there to be touched already
  run(1);
  SO(!pages_open());
  ui_player(0);
  run(1.5);
  frame();
  SO(player_over() == 1);
  drag(200, 200, 0, 220, true);
  run(1.5);
  SO(!player_is_open() && player_over() == 0);
}
// ---- how a finger is answered, frame by frame

static void go(double seconds) {
  for (int i = 0; i < (int)(seconds * 60); i++) run(1 / 60.0), frame();
}
static void moves(float x, float y, float dx, float dy, int n) {   // a finger that is down, on by so much n times
  for (int i = 1; i <= n; i++) run(1 / 120.0), app.touch(AZ_MOVE, x + dx * i, y + dy * i, now);
}
static bool is_there(const char *name, float x, float y) {
  frame();
  const AzHot *h = az_hot_at(x, y);
  return h && h->label && !strcmp(h->label, name);
}
static void phone(void) { anew(false, 402, 874), go(.5); }

static void a_finger_that_rests_throws_nothing(void) {
  phone();
  stream_toggle(NULL);
  see(11), go(1);
  app.touch(AZ_TOUCH, 200, 700, now), moves(200, 700, 0, -20, 12);
  float at = page_scroll()->at;
  double lets_go = now + 1;                                   // and no frame in between: nothing moved
  app.touch(AZ_UP, 200, 460, lets_go);
  now = fake_now = lets_go;
  go(1);
  SO(fabsf(page_scroll()->at - at) < 1);
  stream_toggle(NULL);
}
static void what_goes_away_is_gone_for_the_finger(void) {
  phone();
  see(11), go(1);
  page_scroll()->at = 900;
  int n;
  page_open(shelf(&n) + 3, (Spot){.x = 200, .y = 900, .size = 140}), go(1);
  page_back(), run(.1), frame();
  app.touch(AZ_TOUCH, 200, 300, now), moves(200, 300, 0, 3, 50);
  SO(page_scroll() && page_scroll()->at > 600 && page_scroll()->at < 900);   // the page below scrolls, and isn't pulled
  app.touch(AZ_UP, 200, 450, now), go(1);
  SO(pages_open() == 1);
  phone();
  press("IGOR"), go(1), page_back(), run(.05), frame();
  app.touch(AZ_TOUCH, 200, 700, now), moves(200, 700, 0, -4, 20);
  SO(wall_scroll()->at > 40);
  app.touch(AZ_GONE, 200, 620, now);
  phone();                                                    // the player on its way down, and a cover seen large
  AzRect c = named("IGOR")->r;
  ui_player(0), go(1.5), ui_player(-1), run(.1);
  SO(is_there("IGOR", c.x + 60, c.y + 60));
  phone();
  press("IGOR"), go(1), page_back(), run(.08);
  SO(is_there("IGOR", c.x + 60, c.y + 60));                   // and on its way home a cover turns round
  tap(c.x + 60, c.y + 60), go(1);
  SO(pages_open() == 1 && page_in(0) > .99f);
}
static void a_touch_that_is_taken_away_lets_go_of_nothing(void) {
  phone();
  see(11), go(1);
  drag(200, 200, 0, 200, false), app.touch(AZ_GONE, 200, 400, now), go(1);
  SO(page_is_open() && page_over(0) > .99f);
  ui_player(0), go(1.5);
  drag(200, 200, 0, 240, false), app.touch(AZ_GONE, 200, 440, now), go(1);
  SO(player_is_open() && player_in() > .99f);
}
static void the_side_of_the_screen_leads_back(void) {
  phone();
  see(11), go(1);
  page_scroll()->at = 900, frame();
  *fake_did = 0;
  drag(4, 400, 200, 4, true), go(1);
  SO(!pages_open() && !*fake_did);
  see(11), go(1);
  drag(4, 400, 40, 4, false), run(.2), app.touch(AZ_UP, 44, 404, now), go(1);   // not far enough
  SO(page_is_open() && page_over(0) > .99f);
}
static void the_player_comes_up_with_the_finger(void) {
  phone();
  app.touch(AZ_TOUCH, 150, 820, now), moves(150, 820, 0, -8, 40);
  float in = player_in();
  SO(in > .3f && in < .5f);
  go(.5);
  SO(fabsf(player_in() - in) < .01f);                         // it stays with it
  moves(150, 500, 0, 7, 40);
  app.touch(AZ_UP, 150, 780, now), go(1);
  SO(!player_is_open() && player_in() < .01f);
  app.touch(AZ_TOUCH, 150, 820, now), moves(150, 820, 0, -16, 12), app.touch(AZ_UP, 150, 628, now), go(1);
  SO(player_is_open() && player_in() > .99f);
}
static void what_opens_ends_what_the_finger_did(void) {
  phone();
  app.touch(AZ_TOUCH, 150, 820, now), moves(150, 820, 0, -8, 30);
  ui_settings(""), go(1);
  app.touch(AZ_UP, 150, 580, now), app.key(27, false), go(1.5);
  SO(player_in() < .01f || player_in() > .99f);
}
static void a_song_is_only_moved_through_on_purpose(void) {
  phone();
  ui_player(0), go(1.5);
  *fake_did = 0;
  AzRect r = named("Position")->r;
  tap(r.x + r.w * .8f, r.y + 10), go(.2);
  SO(!strstr(fake_did, "seek"));
  float was = song_at();
  app.touch(AZ_TOUCH, r.x + 40, r.y + 10, now), moves(r.x + 40, r.y + 10, 4, 0, 30);
  SO(song_at() > was + 5);                                    // on from where it was, not to where the finger is
  app.touch(AZ_GONE, r.x + 160, r.y + 10, now), go(.2);
  SO(fabsf(song_at() - was) < 3);
  app.touch(AZ_TOUCH, r.x + 200, r.y + 10, now), moves(r.x + 200, r.y + 10, 0, 10, 24), app.touch(AZ_UP, r.x + 200, r.y + 250, now), go(1);
  SO(!player_is_open());
}
static void words_stay_where_they_are_touched(void) {
  phone();
  fake_play(9, 2, 0), ui_player(1), go(1.5);
  AzScroll *w = player_scroll();
  SO(w != NULL);
  if (!w) return;
  float was = w->at;
  app.touch(AZ_TOUCH, 200, 400, now), moves(200, 400, 0, -2, 12);
  app.touch(AZ_UP, 200, 376, now + .2), go(.5);
  SO(w->at >= was && w->at < was + 40);
}
static void what_is_looked_for_stays_above_the_keys(void) {
  phone();
  see(11), go(1), press("Find"), go(.5), typed("zzzz"), go(1), frame();
  int n;
  const AzHot *all = az_hots(&n);
  float y = 9999;
  for (int i = 0; i < n; i++)
    if (all[i].what == H_FIND && all[i].r.w > 100) y = all[i].r.y;
  SO(y > 60 && y < 300);
  az_type_end();
}
static void a_held_finger_goes_on_to_a_choice(void) {
  phone();
  see(11), go(1);
  AzRect r = nth(H_ROW, 1).r;
  *fake_did = 0;
  app.touch(AZ_TOUCH, r.x + 100, r.y + 20, now), go(.8);
  SO(az_choices_are_open());
  AzRect c = named("Play next")->r;
  for (int i = 1; i <= 8; i++) run(1 / 60.0), app.touch(AZ_MOVE, mixf(r.x + 100, c.x + 60, i / 8.f), mixf(r.y + 20, c.y + 20, i / 8.f), now);
  app.touch(AZ_UP, c.x + 60, c.y + 20, now), go(.6);
  SO(!az_choices_are_open());
  SO(strstr(fake_did, "next"));
}
static void nothing_moves_nothing_is_drawn(void) {
  phone();
  stream_toggle(NULL);
  for (int where = 0; where < 4; where++) {
    if (where == 1) see(11);
    if (where == 2) ui_player(0);
    if (where == 3) ui_player(2);
    go(3);
    frame();
    bool moves_ = false;
    for (int i = 0; i < 4; i++) fake_now = now += 1 / 120.0, moves_ = app.step(1 / 120.f, now), frame();
    SO(!moves_);
  }
  ui_player(-1), go(1);
  app.touch(AZ_TOUCH, 200, 300, now), moves(200, 300, 0, 5, 10), go(.5);
  fake_now = now += 1 / 120.0;
  SO(!app.step(1 / 120.f, now));                              // a page held still is still
  app.touch(AZ_GONE, 200, 350, now);
  stream_toggle(NULL);
}

// ---- a window, with a mouse and keys

static void a_pinch_leaves_the_wall_where_it_begins(void) {
  for (int wide = 0; wide < 2; wide++) {
    anew(wide, wide ? 1440 : 402, wide ? 900 : 874);
    app.wheel(AZ_FINGERS, 0, 240, 300, 400), app.wheel(AZ_LIFTED, 0, 0, 300, 400);
    go(1);
    app.pinch(AZ_TOUCH, 1, 300, 500);
    for (int i = 1; i <= 16; i++) app.pinch(AZ_MOVE, 1 - i / 32.f, 300, 500), go(1 / 60.0);
    app.pinch(AZ_UP, .5f, 300, 500);
    go(2);
    float gap = wall_spot(0).y - wall_spot(0).size / 2 - head_height();
    if (gap > 60) printf("gap %.0f, scrolled %.0f, how %d\n", gap, wall_scroll()->at, wall_scroll()->how);
    SO(gap < 60);
  }
  stream_set_app_preference(NULL, "coversPhone", "3"), stream_set_app_preference(NULL, "coversMac", "224");
}
static void a_song_is_heard_as_it_is_moved_through(void) {
  for (int wide = 0; wide < 2; wide++) {
    anew(wide, wide ? 1440 : 402, wide ? 900 : 874);
    ui_player(0), go(1.5);
    AzRect r = named("Position")->r;
    float y = r.y + r.h / 2;
    fake_did[0] = 0;
    app.touch(AZ_TOUCH, r.x + r.w * .25f, y, now), moves(r.x + r.w * .25f, y, r.w / 64, 0, 32);
    SO(scrubbing() && !*fake_did);                            // nothing is told until it is let go of
    float at = song_at();
    go(.5);
    SO(scrubbing() && fabsf(song_at() - at) < 1);
    app.touch(AZ_UP, r.x + r.w * .75f, y, now), go(.1);
    SO(!scrubbing() && !strcmp(fake_did, "seek ") && fabsf(song_at() - at) < 2);
    fake_did[0] = 0;                                          // taken away by the system it is where it was
    at = song_at();
    app.touch(AZ_TOUCH, r.x + r.w * .75f, y, now), moves(r.x + r.w * .75f, y, -r.w / 64, 0, 32);
    app.touch(AZ_GONE, r.x + r.w * .25f, y, now), go(.1);
    SO(!scrubbing() && !*fake_did && fabsf(song_at() - at) < 2);
  }
}
static void a_record_is_turned_by_hand(void) {
  for (int wide = 0; wide < 2; wide++) {
    anew(wide, wide ? 1440 : 402, wide ? 900 : 874);
    ui_player(0), go(1.5);
    AzRect r = named("Record")->r;
    float x = r.x + r.w * .6f, y = r.y + r.h * .3f, at = song_at();
    fake_did[0] = 0;
    app.touch(AZ_TOUCH, x, y, now), moves(x, y, 0, r.h * .4f / 32, 32);   // down on its right side is on with the song
    SO(scrubbing() && player_is_open() && !*fake_did && song_at() > at + .4f && song_at() < at + 8);
    at = song_at();
    app.touch(AZ_UP, x, y + r.h * .4f, now), go(.1);
    SO(!scrubbing() && !strcmp(fake_did, "seek ") && fabsf(song_at() - at) < 1);
  }
}
// Rested on, a row comes off the list; the others make way, and stay so until the list has it there. There is no handle.
static void a_row_is_lifted_and_carried(void) {
  phone(), ui_player(2), go(1.5);
  AzRect r = nth(H_JUMP, 1).r;
  float x = r.x + 80, y = r.y + r.h / 2;
  uint64_t key = queue_key(1);
  fake_moved = 0;
  app.touch(AZ_TOUCH, x, y, now), go(.6);
  moves(x, y, 0, 6, 20), go(.3);
  float third = 0;
  int n;
  const AzHot *all = az_hots(&n);
  for (int i = 0; i < n; i++)
    if (all[i].what == H_JUMP && all[i].n == 2) third = all[i].r.y;
  SO(fabsf(third - r.y) < 2);                                 // the next one stands where it stood
  app.touch(AZ_UP, x, y + 120, now), go(1.5);
  SO(fake_moved == key && queue_key(3) == key);
  app.touch(AZ_TOUCH, x, y, now), moves(x, y, 0, -8, 12);     // at once it is the list that moves
  SO(player_scroll()->at > 40);
  app.touch(AZ_UP, x, y - 96, now), go(1);
}
// What is on its way is caught where it is, and goes on from there.
static void what_moves_can_be_caught(void) {
  phone(), ui_player(0), go(1.5);
  drag(200, 200, 0, 60, false);
  float in = player_in();
  SO(in < .95f && in > .85f);
  app.touch(AZ_UP, 200, 260, now), run(.05);
  float back = player_in();
  SO(back > in && back < 1);
  app.touch(AZ_TOUCH, 200, 260, now), moves(200, 260, 0, 9, 1), frame();
  float caught = player_in();
  go(.2);                                                     // and rests
  SO(fabsf(caught - back) < .02f);
  app.touch(AZ_UP, 200, 269, now), go(1);
  SO(player_is_open() && player_in() == 1);
  app.touch(AZ_TOUCH, 200, 260, now), moves(200, 260, 0, 14, 8), app.touch(AZ_UP, 200, 372, now), go(1);   // thrown: it goes though it was pulled only a little
  SO(!player_is_open());
}
static int records_out(void) {                                    // how many are out of their sleeves
  AzOut o = frame();
  int n = 0;
  for (int i = 0; i < o.body_count; i++) n += o.bodies[i].id[0] == 1 && !(o.bodies[i].id[2] & 9);
  return n;
}
static void a_record_is_only_out_while_it_plays(void) {
  for (int wide = 0; wide < 2; wide++) {
    anew(wide, wide ? 1280 : 402, wide ? 800 : 874), go(.5);
    stream_toggle(NULL);
    ui_show(playlist(1)), go(2);
    SO(records_out() == 0);
    ui_player(0), go(2);
    SO(records_out() == 0);
    stream_toggle(NULL), go(2);
    SO(records_out() == 1);
    stream_toggle(NULL), go(2);
    SO(records_out() == 0);
    stream_toggle(NULL);
  }
}
// Covers are covers: an artist's records stand as the library's do, as large, and are played from there too.
static void every_wall_is_the_same_wall(void) {
  for (int wide = 0; wide < 2; wide++) {
    anew(wide, wide ? 1920 : 402, wide ? 1050 : 874), go(.5);
    float size = nth(H_ITEM, 1).r.w;
    const StreamPlayer *p = stream_player(NULL);
    open_artist(p->track->artist_id, "x"), stream_release(p), go(1.5);
    az_scroll_to(page_scroll(), 600), go(1);
    AzRect r = nth(H_RELEASE, 1).r;
    SO(fabsf(r.w - size) < size * .12f);
    if (!wide) continue;
    app.pointer(r.x + r.w / 2, r.y + r.h / 2), go(.5);
    SO(nth(H_RELEASE_PLAY, 1).r.w > 20);
  }
}
static void window_(void) { anew(true, 1280, 800), go(.5); }
static void click(float x, float y, int n) {
  app.pointer(x, y), run(.02), frame();
  az_clicks = n;
  app.touch(AZ_TOUCH, x, y, now), run(.03), app.touch(AZ_UP, x, y, now + .03);
  az_clicks = 0;
}
static void two_clicks_mean_one(void) {
  window_();
  see(11), go(1);
  AzRect r = nth(H_ROW, 3).r;
  *fake_did = 0;
  click(r.x + 200, r.y + 20, 1), run(.1);
  char once[256];
  snprintf(once, sizeof once, "%s", fake_did);
  click(r.x + 200, r.y + 20, 2), go(.3);
  SO(*once && !strcmp(once, fake_did));
  page_back(), go(1);
  *fake_did = 0;
  click(760, 420, 1), run(.12), click(760, 420, 2), go(1);
  SO(page_is_open() && !*fake_did);
}
static void a_click_is_where_it_ends(void) {
  window_();
  AzRect c = named("IGOR")->r;
  app.touch(AZ_TOUCH, c.x + 60, c.y + 60, now), go(.8), app.touch(AZ_MOVE, c.x + 80, c.y + 70, now), app.touch(AZ_UP, c.x + 80, c.y + 70, now), go(1);
  SO(page_is_open() && !az_choices_are_open());                      // held long, and not quite still
  page_back(), run(.05);
  click(c.x + 60, c.y + 60, 1), go(1);                        // and the wall answers while the page goes
  SO(page_is_open());
}
static void a_song_is_dragged_to_its_place_and_to_the_queue(void) {
  window_();
  see(11), go(1);
  AzRect r = nth(H_ROW, 2).r;
  *fake_did = 0;
  app.touch(AZ_TOUCH, r.x + 200, r.y + 20, now), moves(r.x + 200, r.y + 20, 0, 10, 13), go(.1), app.touch(AZ_UP, r.x + 200, r.y + 150, now), go(.4);
  SO(strstr(fake_did, "move") && !strstr(fake_did, "play"));
  r = nth(H_ROW, 2).r;                                        // a little way is a move too, and no click
  *fake_did = 0;
  app.touch(AZ_TOUCH, r.x + 200, r.y + 20, now), moves(r.x + 200, r.y + 20, 0, 3, 10), go(.1), app.touch(AZ_UP, r.x + 200, r.y + 50, now), go(.4);
  SO(strstr(fake_did, "move") && !strstr(fake_did, "play"));
  ui_beside(2), go(1);
  r = nth(H_ROW, 2).r;
  *fake_did = 0;
  float to = 1280 - 100;
  app.touch(AZ_TOUCH, r.x + 200, r.y + 20, now), moves(r.x + 200, r.y + 20, (to - r.x - 200) / 20, 6, 20), app.touch(AZ_UP, to, r.y + 140, now), go(.4);
  SO(strstr(fake_did, "later") && !strstr(fake_did, "move"));
  page_back(), ui_beside(2), go(1);
}
static void the_keys_reach_everything(void) {
  window_();
  see(11), go(1);
  *fake_did = 0;
  app.key('\n', false), go(.3);
  SO(*fake_did);                                              // a page just opened plays from its top
  app.key('N', false), go(.6);
  SO(page_scroll()->at > 200);
  app.key('E', false), go(.6);
  float end_ = page_scroll()->at;
  app.key('H', false), go(.6);
  SO(end_ > 400 && page_scroll()->at < 2);
  app.key('d', false), app.key('d', false);
  az_shift = true;
  app.key('d', false), app.key('d', false);
  az_shift = false;
  SO(page_keyed()->picked_n == 3);
  AzRect r = nth(H_ROW, 1).r;
  app.secondary(r.x + 200, r.y + 10), go(.5);
  SO(az_choices_are_open());
  *fake_did = 0;
  app.key('d', false), app.key('\n', false), go(.4);
  SO(!az_choices_are_open() && strstr(fake_did, "next"));
  ui_settings(""), go(1);
  app.key('d', false), app.key('d', false), app.key('\n', false), go(1);
  frame();
  SO(named("Spotify") != NULL);
  app.key(27, false), go(1);
  ui_search("ty"), go(1);
  int k = 0;
  while (search_item(k) && search_item(k)->kind != STREAM_ARTIST) k++;
  search_open(k), go(1);
  for (int i = 0; i < 12; i++) app.key('d', false), go(.1);
  *fake_did = 0;
  int deep_ = pages_open();
  app.key('\n', false), go(1);
  SO(pages_open() == deep_ + 1);                              // past the songs are the records
}
static void the_queue_goes_by_the_keys(void) {
  window_();
  ui_player(2), go(1.5);
  *fake_did = 0;
  app.key('d', false), app.key('d', false), app.key('\n', false), go(.3);
  SO(strstr(fake_did, "jump"));
  ui_player(-1), go(1);
}
static void nothing_lights_up_under_a_menu(void) {
  window_();
  see(11), go(1);
  AzRect r = nth(H_ROW, 1).r, q = nth(H_ROW, 9).r;
  app.secondary(r.x + 40, r.y + 10), go(.5);
  app.pointer(q.x + q.w - 60, q.y + 20), go(.3);
  frame();
  int n;
  bool more = false;
  const AzHot *all = az_hots(&n);
  for (int i = 0; i < n; i++) more |= all[i].what == H_ROW_MORE;
  SO(!more);
  app.secondary(q.x + q.w - 200, q.y + 20), go(.5);
  SO(az_choices_are_open());                                         // it goes there
  app.key(27, false), go(.5);
}
static void a_screen_reader_does_what_it_says(void) {
  window_();
  *fake_did = 0;
  app.press(H_BAR, 0), go(1);
  SO(player_is_open() && !*fake_did);
  app.key(27, false), go(1);
  SO(app.value(H_SCRUB, 0).kind == AZ_SLIDER && strstr(app.value(H_SCRUB, 0).text, " of ") && app.value(H_SHUFFLE, 0).kind == AZ_SWITCH);
  app.nudge(H_SCRUB, 0, 1);
  SO(strstr(fake_did, "seek"));
  ui_settings(""), go(1), frame();
  int n, from = az_hots_above();
  const AzHot *all = az_hots(&n);
  for (int i = from; i < n; i++) SO(all[i].what >= AZ_MENU);
  app.key(27, false), go(1);
}
static void return_makes_the_playlist(void) {
  window_();
  ui_new_playlist(false), go(1);
  typed("Late"), go(.1);
  az_text_done(), go(1);
  SO(!az_menu_is_open());
}
static void the_end_of_a_list_gives_way(void) {
  window_();
  see(11), go(1);
  for (int i = 0; i < 10; i++) app.wheel(AZ_FINGERS, 0, -30, 900, 400), run(1 / 60.0);
  SO(page_scroll()->at < -10 && page_scroll()->at > -20);     // by a twentieth, as AppKit has it
  app.wheel(AZ_LIFTED, 0, 0, 900, 400), go(1);
  SO(fabsf(page_scroll()->at) < 1);
  app.wheel(AZ_FINGERS, -1, 0, 900, 400), run(1 / 60.0);      // a little to the side at first, and then down
  for (int i = 0; i < 10; i++) app.wheel(AZ_FINGERS, 0, 20, 900, 400), run(1 / 60.0);
  SO(page_scroll()->at > 150);
  app.wheel(AZ_LIFTED, 0, 0, 900, 400), app.key('H', false), go(1);
  for (int i = 0; i < 10; i++) app.wheel(AZ_FINGERS, -12, 0, 900, 400), run(1 / 60.0);   // two fingers to the right
  app.wheel(AZ_LIFTED, 0, 0, 900, 400), go(1);
  SO(!page_is_open());
}

static void with_less_motion_nothing_flies(void) {
  az_still = true;
  for (int wide = 0; wide < 2; wide++) {
    anew(wide, wide ? 1280 : 402, wide ? 800 : 874), go(.5);
    press("IGOR");
    for (int i = 0; i < 40; i++) {
      run(1 / 60.0), frame();
      SO(page_over(0) == 0);                                  // what is under it stays where it is
    }
    SO(page_is_open() && page_in(0) > .99f);
    page_back(), go(1);
    ui_player(0), go(1);
    SO(player_in() > .99f);
    float turn_ = record_turn();
    go(.5);
    SO(record_turn() == turn_);
    ui_player(-1), go(1);
    ui_settings(""), go(1), app.key(27, false), go(1);
  }
  az_still = false;
}

static void escape_is_one_step(void) {
  AzLayer all[32];
  for (int wide = 0; wide < 2; wide++) {
    anew(wide, wide ? 1280 : 402, wide ? 800 : 874), go(.5);
    ui_settings("Spotify"), go(1);
    SO(az_layers(all, 32) == 2);
    app.key(27, false), go(1);
    SO(az_layers(all, 32) == 1 && !strcmp(all[0].name, "Settings") && named("SoundCloud"));   // off Spotify, not out of the settings
    app.key(27, false), app.key(27, false), go(1);            // twice at once is twice
    SO(!az_menu_is_open() && !app.key(27, false));
  }
  see(11), go(1), ui_beside(2), go(1);                        // what was opened last goes first
  app.key(27, false), go(1);
  SO(page_is_open() && !beside_open());
  AzRect r = nth(H_ROW, 1).r;
  app.secondary(r.x + 200, r.y + 10), go(.5), press("Add to playlist"), go(.5);
  SO(az_choices_are_open() && named("New playlist"));
  app.key(27, false), go(.5);
  SO(az_choices_are_open() && named("Play next"));            // back to the list it came from
  app.key(27, false), go(.5);
  SO(!az_choices_are_open() && page_is_open());
}

#include "hands.m"

static int check(void) {
  escape_is_one_step();
  hands();
  with_less_motion_nothing_flies();
  a_pinch_leaves_the_wall_where_it_begins();
  a_song_is_heard_as_it_is_moved_through();
  a_record_is_turned_by_hand();
  a_row_is_lifted_and_carried();
  every_wall_is_the_same_wall();
  what_moves_can_be_caught();
  a_record_is_only_out_while_it_plays();
  two_clicks_mean_one();
  a_click_is_where_it_ends();
  a_song_is_dragged_to_its_place_and_to_the_queue();
  the_keys_reach_everything();
  the_queue_goes_by_the_keys();
  nothing_lights_up_under_a_menu();
  a_screen_reader_does_what_it_says();
  return_makes_the_playlist();
  the_end_of_a_list_gives_way();
  a_finger_that_rests_throws_nothing();
  what_goes_away_is_gone_for_the_finger();
  a_touch_that_is_taken_away_lets_go_of_nothing();
  the_side_of_the_screen_leads_back();
  the_player_comes_up_with_the_finger();
  what_opens_ends_what_the_finger_did();
  a_song_is_only_moved_through_on_purpose();
  words_stay_where_they_are_touched();
  what_is_looked_for_stays_above_the_keys();
  a_held_finger_goes_on_to_a_choice();
  nothing_moves_nothing_is_drawn();
  a_page_goes_with_the_finger();
  the_caret_is_where_it_is();
  a_list_stands_still_under_a_finger();
  up_scrolls_and_down_puts_away();
  the_name_at_the_top_takes_you_there();
  a_finger_that_stops_stops_the_list();
  a_carried_song_goes_with_the_list();
  a_menu_goes_with_its_library();
  a_tap_is_of_what_was_touched();
  songs_are_moved_in_their_own_order_only();
  nothing_is_left_of_a_library_that_is_closed();
  a_pinch_ends_whatever_opens();
  only_what_is_pointed_at_is_opened();
  a_search_asked_for_again_keeps_its_words();
  a_playlist_that_is_deleted_has_no_page();
  keys_are_for_the_page_that_stays();
  a_swipe_is_of_the_song_that_was_touched();
  a_flick_over_the_filters_leaves_the_song_alone();
  long_words_in_any_writing_cost_little();
  a_row_is_only_taken_out_by_letting_go();
  a_song_in_the_hand_stays_under_the_finger();
  many_songs_stay_picked();
  return_opens_what_was_just_typed();
  the_cover_seen_large_is_the_one_on_the_page();
  every_language_can_be_read();
  what_is_out_of_sight_cant_be_touched();
  a_choice_is_made_once();
  a_row_in_the_hand_stays_its_own_song();
  a_record_in_the_hand_leaves_the_next_song_alone();
  a_search_is_seen_when_it_is_typed_in();
  the_bar_opens_wherever_it_is_touched();
  any_text_can_be_pasted();
  ui_close();
  printf("the interface: %s, %ld snapshots left over\n", wrong ? "wrong" : "all is as it should be", fake_held);
  return wrong != 0;
}

// ---- anything at all

static void play(int n, int seed) {
  static const char *queries[] = {"", "t", "ty", "zzz", "é夜", "%s%n", "a very long search that goes on and on and on for longer than the field and then some more"};
  srand(seed);
  long shapes = 0;
  bool wide = false;
  screen(false, 402, 874, 3);
  for (int i = 0; i < n; i++) @autoreleasepool {
    float x = rand() % (int)W, y = rand() % (int)H;
    switch (rand() % 21) {
    case 0: case 1: case 2: case 3: case 4: tap(x, y); break;
    case 5: case 6: case 7: drag(x, y, rand() % 400 - 200, rand() % 900 - 350, rand() % 12); break;
    case 8:
      app.pinch(AZ_TOUCH, 1, x, y);
      for (int k = 3; k--;) app.pinch(AZ_MOVE, .2f + rand() % 40 / 10.f, x, y);
      app.pinch(AZ_UP, .2f + rand() % 40 / 10.f, x, y);
      break;
    case 9:
      typed(queries[rand() % 7]);
      if (rand() % 3 == 0) az_text_done();
      break;
    case 10: case 11: app.wheel((AzWheel)(rand() % 5), rand() % 300 - 150, rand() % 3000 - 1400, x, y); break;
    case 12:
      app.touch(AZ_TOUCH, x, y, now);
      run(.6);
      app.touch(AZ_UP, x, y, now);
      break;
    case 13: app.key("lrud\n\x1b?"[rand() % 7], false); break;
    case 14: app.secondary(x, y); break;
    case 15: app.pointer(x, y); app.sway(x / W - .5f, y / H - .5f); break;
    case 16:
      if (rand() % 3 == 0) fake_playlists = rand() % 14 - 1;
      if (rand() % 3 == 0) ui_say("Something was said");
      if (rand() % 3 == 0) ui_player(rand() % 4 - 1);
      if (rand() % 3 == 0) ui_settings((const char *[]){"", "Spotify", "Music folders", "Downloads", "Last.fm"}[rand() % 5]);
      if (fake_playlists > 12) fake_playlists = 12;
      break;
    case 18:                                                  // with a key held, and what the Edit menu does
      az_shift = rand() % 2;
      az_command = !az_shift;
      tap(x, y);
      az_shift = az_command = false;
      app.key("acxv\x7f"[rand() % 5], rand() % 5 != 4);
      break;
    case 19: ui_pasted(rand() % 2 ? "https://open.spotify.com/track/0123456789012345678901" : "words"); break;
    case 20: {                                                // anything that is on the screen
      int k;
      const AzHot *all = az_hots(&k);
      if (k) {
        AzHot h = all[rand() % k];
        tap(h.r.x + h.r.w / 2, h.r.y + h.r.h / 2);
      }
      if (rand() % 4 == 0) ui_beside(1 + rand() % 2);
      if (rand() % 8 == 0) ui_back();
      break;
    }
    case 17:
      if (rand() % 16 == 0) {                                 // another account's library
        ui_close();
        run(rand() % 8 / 120.0);
        frame();
        tap(x, y);
        app = ui_open((StreamCore *)&W, (UiHost){wish, picture}, wide);
      }
      if (rand() % 24 == 0) {
        wide = !wide;
        screen(wide, wide ? 900 + rand() % 1200 : 402, wide ? 560 + rand() % 700 : 874, wide ? 2 : 3);
      }
      break;
    }
    run(rand() % 24 / 120.0);
    if (i % 2 == 0) shapes += frame().shape_count;
  }
  ui_close();
  printf("%d things done, %ld shapes drawn, %ld snapshots left over\n", n, shapes, fake_held);
}

// ---- somebody who has all day, and misses nothing

static double what_time(void) { return now; }
static void anew_(void) {
  az_menu_close(), az_choices_close(), see_cover_end(), player_close(), beside_close(), pages_back(), search_end();
  az_type_end();
  run(1), frame();
  wall_scroll()->at = 0;
  frame();
}
static void draw_one(void) { frame(); }
static bool wanders(int what) { return what == H_LINE; }
static int robot(int steps, int only) {
  static const struct { bool wide; float w, h; } sizes[] = {{true, 1280, 800}, {true, 720, 520}, {true, 1920, 1100}, {false, 402, 874}, {false, 375, 667}, {true, 980, 640}, {false, 320, 693}};
  int all = 0;
  fake_silent = true;
  for (int i = 0; i < 7; i++) {
    if (only >= 0 && i != only) continue;
    anew(sizes[i].wide, sizes[i].w, sizes[i].h);
    printf("%.0f x %.0f\n", W, H);
    all += az_robot(&(AzRobot){.app = app, .wide = sizes[i].wide, .w = W, .h = H, .run = run, .look = draw_one, .now = what_time, .fresh = anew_, .wanders = wanders}, steps, getenv("SEED") ? atoi(getenv("SEED")) : 7);
  }
  ui_close();
  return all > 0;
}

int main(int argc, char **argv) {
  @autoreleasepool {
    setvbuf(stdout, NULL, _IOLBF, 0);
    NSString *engine = @(getenv("ENGINE") ?: ".");
    covers = [engine stringByAppendingPathComponent:@"assets/covers"];
    NSData *font = [NSData dataWithContentsOfFile:[engine stringByAppendingPathComponent:@"assets/SF.ttf"]];
    az_init(font.bytes, font.length);
    az_system_letters();
    fake_open();
    if (argc > 1 && !strcmp(argv[1], "check")) return check();
    if (argc > 1 && !strcmp(argv[1], "robot")) return robot(argc > 2 ? atoi(argv[2]) : 256, argc > 3 ? atoi(argv[3]) : -1);
    if (argc > 2 && !strcmp(argv[1], "play")) return play(atoi(argv[2]), argc > 3 ? atoi(argv[3]) : 7), 0;
    dev = MTLCreateSystemDefaultDevice();
    queue = [dev newCommandQueue];
    az_pictures_open([NSFileManager.defaultManager.currentDirectoryPath stringByAppendingPathComponent:@"build/ui-covers"], 1 << 30);
    gpu = az_gpu(dev, [engine stringByAppendingPathComponent:@"build"], (AzRoom){4, 64, 128});
    if (argc > 1 && !strcmp(argv[1], "whole")) return covers_are_whole();
    if (argc > 2 && !strcmp(argv[1], "films")) {
      out = @(argv[2]);
      argc > 3 ? record_films() : films();
    } else if (argc > 2 && !strcmp(argv[1], "flows")) {
      out = @(argv[2]);
      flows();
    } else if (argc > 2 && !strcmp(argv[1], "window-flows")) {
      out = @(argv[2]);
      window_flows();
    } else if (argc > 2 && !strcmp(argv[1], "large")) {
      out = @(argv[2]);
      large();
    } else if (argc > 2 && !strcmp(argv[1], "window-ways")) {
      out = @(argv[2]);
      window_ways();
    } else if (argc > 2 && !strcmp(argv[1], "menus")) {
      out = @(argv[2]);
      menus();
    } else if (argc > 2 && !strcmp(argv[1], "shots")) {
      out = @(argv[2]);
      if (argc > 3) window_shots();                           // the phone's and the window's side by side: run.sh starts both
      else shots(), languages();
    } else if (argc > 2 && !strcmp(argv[1], "edges")) {
      out = @(argv[2]);
      edges();
    } else if (argc > 2 && !strcmp(argv[1], "records")) {
      out = @(argv[2]);
      records();
    } else if (argc > 1 && !strcmp(argv[1], "window")) window();
    else benches();
  }
}
