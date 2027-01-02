// Native regression tests. Includes the actual renderer and event handlers.
#include "../src/MatrixDesktop.cpp"
#include <cassert>
#include <iostream>

static void CheckActiveList() {
 auto& screen=screens.front();
 std::vector<uint32_t> sorted=screen.activePixels;
 std::sort(sorted.begin(),sorted.end());
 assert(std::adjacent_find(sorted.begin(),sorted.end())==sorted.end());
 for(auto index:sorted)assert(index<size_t(screen.width)*screen.height && screen.pixels[index]);
 size_t lit=0; for(size_t i=0;i<size_t(screen.width)*screen.height;i++)if(screen.pixels[i])++lit;
 assert(lit==sorted.size());
}
int main() {
 auto& screen=screens.emplace_back();
 started=GetTickCount64();

 uint32_t parsed=123;
 assert(ParseAccent(L"00AaFf",parsed) && parsed==0x00AAFF);
 assert(!ParseAccent(L"12GG34",parsed) && parsed==0x00AAFF);
 assert(!ParseAccent(L"1234567",parsed));
 assert(screen.EnsureSurface(280,140,14));


 // Compare incremental restoration against full reference composition per pixel.
 // Exercise image/solid wallpaper, glyph clears, expiration and accent changes.
 std::vector<uint32_t> composed(size_t(screen.width)*screen.height);
 screen.displayPixels=composed.data();
 for(bool solid : {false,true}) {
  screen.wallpaperSolid=solid;screen.wallpaperColor=0xff18345a;
  screen.wallpaperPixels.resize(composed.size());
  for(size_t i=0;i<composed.size();++i)screen.wallpaperPixels[i]=0xff000000|((i*7919)&0xffffff);
  screen.ResetAnimation(L"Incremental composition test");screen.CompositeRain(true);
  for(int frame=0;frame<250;++frame) {
   if(frame==90)accent=0x33bbff;
   if(frame==120)draining=true;
   screen.Advance(50);screen.CompositeRain();
   for(size_t i=0;i<composed.size();++i)
    assert(screen.displayPixels[i]==BlendWallpaper(screen.pixels[i],screen.WallpaperPixel(uint32_t(i))));
  }
  draining=false;
 }
 screen.displayPixels=nullptr;screen.wallpaperPixels.clear();screen.wallpaperSolid=false;
 accent=0xD65A00;screen.ResetAnimation(L"Composition test complete");

 // Exhaust all opacity/channel inputs against the original integer formula.
 for(unsigned a=0;a<256;++a)for(unsigned c=0;c<256;++c) {
  uint32_t foreground=(a<<24)|((214*a/255)<<16)|((90*a/255)<<8)|(17*a/255);
  uint32_t background=0xff000000|(c<<16)|((255-c)<<8)|((c*73)&255);
  unsigned inv=255-a;
  uint32_t reference=0xff000000|
   (((foreground>>16&255)+(background>>16&255)*inv/255)<<16)|
   (((foreground>>8&255)+(background>>8&255)*inv/255)<<8)|
   ((foreground&255)+(background&255)*inv/255);
  assert(BlendWallpaper(foreground,background)==reference);
 }
 // Fading blends into the wallpaper, including white and saturated images.
 assert(BlendWallpaper(0,0xffabcdef)==0xffabcdef);
 assert(BlendWallpaper(0xffd65a00,0xffffffff)==0xffd65a00);
 auto fading=BlendWallpaper(0x40351600,0xffffffff);
 assert(((fading>>16)&255)>=191 && ((fading>>8)&255)>=191 && (fading&255)>=191);
  for(unsigned a=0;a<256;a++) {
  uint32_t p=(a<<24)|((214*a/255)<<16)|((90*a/255)<<8);
  uint32_t bg=BlendWallpaper(a<<24,0xff070706)&0xffffff;
  assert((0xff000000|((p&0xffffff)+bg))==BlendWallpaper(p,0xff070706));
 }
 accent=0x0000FF;screen.Advance(50);screen.Advance(50);
 assert(!screen.activePixels.empty());
 for(auto index:screen.activePixels)assert((screen.pixels[index]&255)>0 && !(screen.pixels[index]&0x00ffff00));
 screen.Advance(62.5);CheckActiveList();
 accent=0xD65A00;screen.ResetAnimation(L"Test reset after blue");
 screen.Advance(50);screen.Advance(50); assert(!screen.activePixels.empty());
 for(int i=0;i<120;i++){screen.Advance(62.5);CheckActiveList();}
 const auto savedDrops=screen.drops;
 const auto savedBitmap=screen.bitmap;
 const auto savedReset=screen.resetCount;
 assert(screen.EnsureSurface(280,140,14));


 assert(screen.bitmap==savedBitmap && screen.drops==savedDrops && screen.resetCount==savedReset);

 // A stalled frame draws just the next row, as the original interval does.
 screen.ResetAnimation(L"Test timing");
 screen.drops.assign(screen.drops.size(),0);
 screen.Advance(0);
 screen.Advance(250);
 for(auto row:screen.drops)assert(row==1);
 for(int y=28;y<screen.height;y++)for(int x=0;x<screen.width;x++)assert(!screen.pixels[size_t(y)*screen.width+x]);
 CheckActiveList();
 screen.Advance(3600000); CheckActiveList(); // Long sleep remains bounded and valid.
 for(auto row:screen.drops)assert(row==2); // No rephasing or time jump after a stall.

 // Replay the supplied script.js draw/increment/random-reset ordering with
 // an identical RNG stream, including random glyph picks off-screen.
 screen.ResetAnimation(L"Original script replay");
 auto expected=screen.drops;uint32_t referenceRng=screen.rng;
 auto referenceRandom=[&](){referenceRng^=referenceRng<<13;referenceRng^=referenceRng>>17;referenceRng^=referenceRng<<5;return referenceRng;};
 for(int frame=0;frame<500;frame++) {
  for(auto& row:expected) {
   referenceRandom(); // script.js picks one character for every column.
   ++row;
   if(row*screen.cell>screen.height && double(referenceRandom())/4294967296.0>0.975)row=0;
  }
  screen.Advance(frame%7==0?700:50);
  assert(screen.drops==expected && screen.rng==referenceRng);CheckActiveList();
 }
 // Columns remain scattered rather than cycling as a band.
 screen.ResetAnimation(L"Original generation distribution");
 for(int i=0;i<800;i++)screen.Advance(50);
 auto scattered=screen.drops;std::sort(scattered.begin(),scattered.end());
 assert(std::unique(scattered.begin(),scattered.end())-scattered.begin()>screen.drops.size()/2);
 // Draining never restarts streams and eventually clears every trail pixel.
 draining=true;screen.Advance(50);
 const auto resumeDrops=screen.drops;const auto resumePixels=screen.activePixels;
 const auto resumeResets=screen.resetCount;
 std::vector<uint32_t> resumeBitmap(screen.pixels,screen.pixels+size_t(screen.width)*screen.height);
 ControlProc(nullptr,WM_APP+11,0,0);
 assert(!draining && screen.drops==resumeDrops && screen.activePixels==resumePixels && screen.resetCount==resumeResets);
 assert(std::equal(resumeBitmap.begin(),resumeBitmap.end(),screen.pixels));
 draining=true;
 for(int i=0;i<1000;i++)screen.Advance(50);
 assert(screen.activePixels.empty());
 for(auto row:screen.drops)assert(row*screen.cell>screen.height);
 draining=false;screen.ResetAnimation(L"Drain test completed");
 // Hidden local windows exercise session and display notifications safely.
 WNDCLASSW cls{};cls.hInstance=GetModuleHandleW(nullptr);cls.lpfnWndProc=DefWindowProcW;cls.lpszClassName=L"AShellMatrixTest";
 RegisterClassW(&cls);
 control=CreateWindowW(cls.lpszClassName,L"",WS_POPUP,0,0,1,1,nullptr,nullptr,cls.hInstance,nullptr);
 parent=control;
 screen.wall=CreateWindowW(cls.lpszClassName,L"",WS_CHILD,0,0,1,1,parent,nullptr,cls.hInstance,nullptr);
 assert(control && screen.wall);
 notificationsRegistered=true;desktopAvailable=true;nextDesktopCheck=GetTickCount64()+60000;
 const auto promptResets=screen.resetCount;const auto promptDrops=screen.drops;
 desktopAvailable=false;Tick();
 assert(screen.drops==promptDrops && screen.resetCount==promptResets);
 desktopAvailable=true;screen.lastFrame=GetTickCount64()-50;Tick();
 assert(screen.drops!=promptDrops && screen.resetCount==promptResets && timerInterval==50);
 SessionChanged(WTS_CONSOLE_DISCONNECT);Tick();
 SessionChanged(WTS_CONSOLE_CONNECT);nextDesktopCheck=GetTickCount64()+60000;Tick();
 ControlProc(control,WM_POWERBROADCAST,PBT_APMSUSPEND,0);Tick();
 screen.lastFrame=GetTickCount64()-3600000;
 ControlProc(control,WM_POWERBROADCAST,PBT_APMRESUMEAUTOMATIC,0);nextDesktopCheck=GetTickCount64()+60000;Tick();
 assert(GetTickCount64()-screen.lastFrame<100);
 assert(screen.resetCount==promptResets);
 const auto beforeLock=screen.resetCount;
 SessionChanged(WTS_SESSION_LOCK);
 const auto preparedDrops=screen.drops;
 Tick(); assert(locked && screen.drops==preparedDrops && timerInterval==250);
 assert(screen.resetCount==beforeLock+1 && screen.activePixels.empty());
 for(auto row:screen.drops)assert(row<1);
 SessionChanged(WTS_SESSION_UNLOCK);
 nextDesktopCheck=GetTickCount64()+60000;
 
 const auto beforeUnlock=screen.resetCount;
 Tick(); assert(!locked && screen.resetCount==beforeUnlock && screen.activePixels.empty());
 for(auto row:screen.drops)assert(row<1);
 SessionChanged(WTS_SESSION_UNLOCK);
 nextDesktopCheck=GetTickCount64()+60000;
 Tick(); assert(screen.resetCount==beforeUnlock); // Duplicate unlock is harmless.
 
 // A blocked external render loop cannot change or stall the main stream.
 std::promise<void> blocked,release;
 auto gate=release.get_future();
 std::thread external([&]{
  secondary=true;
  assert(screens.empty() && !control && !parent);
  auto& isolated=screens.emplace_back();
  assert(isolated.EnsureSurface(160,160,14));
  isolated.Advance(50);
  blocked.set_value();
  gate.wait();
  screens.clear();
 });
 blocked.get_future().wait();
 const auto seed=screen.rng;
 for(int i=0;i<5;i++)screen.Advance(50);
 assert(screen.rng!=seed && !secondary && screens.size()==1);
 release.set_value();external.join();
 // Use a hidden parent, never Explorer, for simulated display changes.
 cls.lpfnWndProc=WallProc;cls.lpszClassName=L"MatrixDesktopLayer";
 assert(RegisterClassW(&cls));
 DestroyWindow(screen.wall);screen.wall=nullptr;
 screen.device=L"main";
 MonitorLayout mainDisplay{L"main",{0,0,2880,1800},28};
 MonitorLayout leftDisplay{L"external",{-1920,0,0,1080},14};
 assert(ApplyLayout({mainDisplay}));
 for(int frame=0;frame<60;++frame)screen.Advance(50);
 const auto firstImage=screen.bitmap;
 const auto firstWindow=screen.wall;
 const auto firstDrops=screen.drops;
 const auto firstPixels=screen.activePixels;
 const auto firstSeed=screen.rng;
 const auto firstResets=screen.resetCount;
 auto intact=[&](){
  assert(screen.bitmap==firstImage && screen.wall==firstWindow && screen.drops==firstDrops);
  assert(screen.activePixels==firstPixels && screen.rng==firstSeed && screen.resetCount==firstResets);
  RECT actual{};
  assert(GetWindowRect(screen.wall,&actual) && EqualRect(&actual,&mainDisplay.bounds));
  CheckActiveList();
 };
 assert(ApplyLayout({leftDisplay,mainDisplay}));
 intact();
 assert(screens.size()==2);
 auto& other=screens.back();
 assert(other.wall!=screen.wall && other.bitmap!=screen.bitmap && other.cell==14 && screen.cell==28);
 assert(other.width==1920 && other.height==1080 && other.drops.size()==138);
 assert(other.rng!=screen.rng && other.displayPixels!=screen.displayPixels);
 for(int i=0;i<80;i++)other.Advance(50);
 assert(!other.activePixels.empty());intact();
 const auto externalDrops=other.drops;
 for(RECT bounds : {RECT{2880,320,4800,1400},RECT{0,-1080,1920,0},RECT{-1920,0,0,1080}}){
  leftDisplay.bounds=bounds;
  assert(ApplyLayout({mainDisplay,leftDisplay}));
  RECT actual{};
  assert(GetWindowRect(other.wall,&actual) && EqualRect(&actual,&bounds));
  assert(other.drops==externalDrops);
  intact();
 }
 // Reproduce Explorer shifting after WM_DISPLAYCHANGE in either direction.
 // No timer, animation tick or monitor enumeration is allowed before checking.
 for(int x:{-1920,0,-1920,0}) {
  assert(SetWindowPos(parent,nullptr,x,0,1,1,SWP_NOACTIVATE|SWP_NOZORDER));
  ControlProc(control,WM_APP+12,0,0);intact();
  assert(other.drops==externalDrops);
 }
 assert(SetWindowPos(parent,nullptr,80,40,1,1,SWP_NOACTIVATE|SWP_NOZORDER));
 ControlProc(control,WM_DISPLAYCHANGE,32,0);intact();
 assert(!CanPresent(screen));
 intact();
 auto pause=std::promise<WallpaperFrame>();
 screen.background=pause.get_future();
 screen.wallpaperPending=false;
 // A deliberately stalled decode must not block repaint or change any column.
 assert(screen.ReloadWallpaper());intact();
 assert(screen.background.valid());
 RefreshWallpapers();
 WallpaperFrame stale;
 stale.ready=true;stale.color=0xff12abcd;
 pause.set_value(std::move(stale));
 assert(screen.ReloadWallpaper() && screen.wallpaperColor!=0xff12abcd);intact();
 assert(ApplyLayout({leftDisplay,mainDisplay}));intact();
 leftDisplay.bounds={-1080,0,0,1920};
 assert(ApplyLayout({mainDisplay,leftDisplay}));
 assert(other.width==1080 && other.height==1920);intact();
 leftDisplay.cell=21;
 assert(ApplyLayout({mainDisplay,leftDisplay}) && other.cell==21);intact();
 auto retired=other.wall;
 assert(ApplyLayout({mainDisplay}) && !IsWindow(retired));
 assert(screens.size()==1);intact();
 assert(!ApplyLayout({}));intact();
 assert(ApplyLayout({mainDisplay,leftDisplay}));intact();
 assert(screens.size()==2);
 // A lost child can be attached again without discarding either simulation.
 auto& replacement=screens.back();
 auto oldBitmap=replacement.bitmap;
 assert(DestroyWindow(replacement.wall) && !replacement.wall);
 assert(ApplyLayout({mainDisplay,leftDisplay}));
 assert(replacement.wall && replacement.bitmap==oldBitmap);intact();
 ControlProc(control,WM_APP+10,0,0);
 for(auto& layer:screens)for(auto row:layer.drops)assert(row>0);
 ControlProc(control,WM_APP+11,0,0);
 SessionChanged(WTS_SESSION_LOCK);
 for(auto& layer:screens)assert(layer.activePixels.empty());
 SessionChanged(WTS_SESSION_UNLOCK);
 KillTimer(control,1);screens.clear();DestroyWindow(control);control=parent=nullptr;
 std::cout << "PASS: animation, sleep, lock, independent mixed-DPI displays, move, unplug, reconnect, host shift.\n";
}
