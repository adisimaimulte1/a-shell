// Cached wallpaper composition uses the proven GDI desktop child. Only the
// current/previously lit pixels are recomposited; images decode on changes only.
#include <shobjidl.h>
#include <gdiplus.h>
static thread_local ULONG_PTR gdiplusToken;
static thread_local ULONGLONG nextWallpaperPoll=0;
static thread_local std::wstring observedWallpaper;
static thread_local FILETIME observedWriteTime{};
static thread_local bool wallpaperObserved=false;
static void PollWallpaper(ULONGLONG now) {
 if(now<nextWallpaperPoll)return;
 nextWallpaperPoll=now+2000;
 wchar_t path[32768]{};
 if(!SystemParametersInfoW(SPI_GETDESKWALLPAPER,32768,path,0))return;
 WIN32_FILE_ATTRIBUTE_DATA data{};GetFileAttributesExW(path,GetFileExInfoStandard,&data);
 if(wallpaperObserved && (observedWallpaper!=path || CompareFileTime(&observedWriteTime,&data.ftLastWriteTime)!=0))RefreshWallpapers();
 observedWallpaper=path;observedWriteTime=data.ftLastWriteTime;wallpaperObserved=true;
}
static uint32_t BlendWallpaper(uint32_t foreground,uint32_t background) {
 unsigned inv=255-(foreground>>24);
 // Two independent 16-bit lanes scale red/blue together. For x<=65025,
 // (x+1+(x>>8))>>8 is exactly floor(x/255), including both endpoints.
 uint32_t rb=(background&0x00ff00ff)*inv;
 rb=((rb+0x00010001+((rb>>8)&0x00ff00ff))>>8)&0x00ff00ff;
 uint32_t g=((background>>8)&255)*inv;
 g=(g+1+(g>>8))>>8;
 return 0xff000000|((foreground&0x00ffffff)+rb+(g<<8));
}
uint32_t RainSurface::WallpaperPixel(uint32_t index) const{return wallpaperSolid?wallpaperColor:wallpaperPixels[index];}
void RainSurface::CompositeRain(bool clear) {
 if(!displayPixels || (!wallpaperSolid && wallpaperPixels.size()!=size_t(width)*height))return;
 if(clear){if(wallpaperSolid)std::fill(displayPixels,displayPixels+size_t(width)*height,wallpaperColor);else memcpy(displayPixels,wallpaperPixels.data(),wallpaperPixels.size()*4);}
 if(wallpaperSolid) {
  // One background contribution per opacity, not three divisions per pixel.
  static thread_local uint32_t background[256],cachedColor=0;
  if(cachedColor!=wallpaperColor) {
   for(unsigned a=0;a<256;a++)background[a]=BlendWallpaper(a<<24,wallpaperColor)&0xffffff;
   cachedColor=wallpaperColor;
  }
  for(auto index:activePixels){uint32_t p=pixels[index];displayPixels[index]=0xff000000|((p&0xffffff)+background[p>>24]);}
 } else for(auto index:activePixels)displayPixels[index]=BlendWallpaper(pixels[index],wallpaperPixels[index]);
}
void RainSurface::FreeWallpaper() {
 if(displayDC){SelectObject(displayDC,displayPrevious);DeleteObject(displayBitmap);DeleteDC(displayDC);}
 // A worker owns no RainSurface or GDI handles from this thread.
 // Dropping a packaged-task future never waits for a disconnected monitor.
 background={};reloadAfter=0;wallpaperPending=true;
 displayDC=nullptr;displayBitmap=nullptr;displayPixels=nullptr;wallpaperPixels.clear();wallpaperSolid=false;
}
static void PaintWallpaperImage(Gdiplus::Graphics& g,const wchar_t* path,RECT r,DESKTOP_WALLPAPER_POSITION mode) {
 if(!path || !*path)return;
 Gdiplus::Bitmap image(path);
 if(image.GetLastStatus()!=Gdiplus::Ok || !image.GetWidth() || !image.GetHeight()){Log(L"Wallpaper image unavailable; using desktop color");return;}
 const float iw=float(image.GetWidth()),ih=float(image.GetHeight());
 float rw=float(r.right-r.left),rh=float(r.bottom-r.top),dw=iw,dh=ih;
 auto state=g.Save();g.SetClip(Gdiplus::Rect(r.left,r.top,int(rw),int(rh)));
 if(mode==DWPOS_TILE){
  for(int y=r.top;y<r.bottom;y+=int(ih))for(int x=r.left;x<r.right;x+=int(iw))g.DrawImage(&image,x,y,int(iw),int(ih));
 } else {
  if(mode==DWPOS_STRETCH){dw=rw;dh=rh;}
  else if(mode==DWPOS_FIT || mode==DWPOS_FILL || mode==DWPOS_SPAN){float scale=mode==DWPOS_FIT?std::min(rw/iw,rh/ih):std::max(rw/iw,rh/ih);dw=iw*scale;dh=ih*scale;}
  Gdiplus::ImageAttributes attributes;attributes.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
  g.DrawImage(&image,Gdiplus::RectF(r.left+(rw-dw)/2,r.top+(rh-dh)/2,dw,dh),0,0,iw,ih,Gdiplus::UnitPixel,&attributes);
 }
 g.Restore(state);
}
// The renderer must never block on Explorer COM, file I/O or image decoding.
// Only the immutable physical rectangle crosses into the worker.
static WallpaperFrame DecodeDesktop(RECT bounds) {
 const int width=bounds.right-bounds.left,height=bounds.bottom-bounds.top;
 WallpaperFrame frame;
 frame.image.resize(size_t(width)*height);
 IDesktopWallpaper* manager=nullptr;
 HRESULT hr=CoCreateInstance(CLSID_DesktopWallpaper,nullptr,CLSCTX_ALL,IID_PPV_ARGS(&manager));
 COLORREF color=GetSysColor(COLOR_DESKTOP);DESKTOP_WALLPAPER_POSITION mode=DWPOS_FILL;
 if(SUCCEEDED(hr)){manager->GetBackgroundColor(&color);manager->GetPosition(&mode);}
 {
  Gdiplus::Bitmap target(width,height,width*4,PixelFormat32bppRGB,
                           reinterpret_cast<BYTE*>(frame.image.data()));
  Gdiplus::Graphics g(&target);g.Clear(Gdiplus::Color(255,GetRValue(color),GetGValue(color),GetBValue(color)));
  g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
  UINT count=0;if(manager)manager->GetMonitorDevicePathCount(&count);
  if(count){
   for(UINT i=0;i<count;i++){
    LPWSTR id=nullptr,path=nullptr;RECT r{};
    if(SUCCEEDED(manager->GetMonitorDevicePathAt(i,&id)) && manager->GetMonitorRECT(id,&r)==S_OK && SUCCEEDED(manager->GetWallpaper(id,&path))){
     if(mode==DWPOS_SPAN) {
      frame.ready=true;
      // A Windows "Span" wallpaper retains its virtual-desktop crop.
      int x=GetSystemMetrics(SM_XVIRTUALSCREEN)-bounds.left;
      int y=GetSystemMetrics(SM_YVIRTUALSCREEN)-bounds.top;
      PaintWallpaperImage(g,path,{x,y,x+GetSystemMetrics(SM_CXVIRTUALSCREEN),y+GetSystemMetrics(SM_CYVIRTUALSCREEN)},mode);
     } else if(EqualRect(&r,&bounds)){frame.ready=true;PaintWallpaperImage(g,path,{0,0,width,height},mode);}
    }
    CoTaskMemFree(id);CoTaskMemFree(path);if(mode==DWPOS_SPAN)break;
   }
  } else {
   frame.ready=true;
   wchar_t path[32768]{};SystemParametersInfoW(SPI_GETDESKWALLPAPER,32768,path,0);
   PaintWallpaperImage(g,path,RECT{0,0,width,height},mode);
  }
 }
 if(manager)manager->Release();
 if(!frame.ready)return frame;
 frame.color=frame.image.front()|0xff000000;
 bool solid=true;
 for(auto& pixel:frame.image){pixel|=0xff000000;if(pixel!=frame.color)solid=false;}
 if(solid)frame.image.clear();
 return frame;
}
using WallpaperTask=std::packaged_task<WallpaperFrame()>;
static void CALLBACK LoadDesktop(PTP_CALLBACK_INSTANCE,void* context) {
 std::unique_ptr<WallpaperTask> job(static_cast<WallpaperTask*>(context));
 HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
 (*job)();
 if(SUCCEEDED(hr))CoUninitialize();
}
bool RainSurface::ReloadWallpaper() {
 if(!width || !height)return false;
 if(!gdiplusToken){Gdiplus::GdiplusStartupInput input;if(Gdiplus::GdiplusStartup(&gdiplusToken,&input,nullptr)!=Gdiplus::Ok)return false;}
 if(!displayDC){
  BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=-height;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
  displayDC=CreateCompatibleDC(nullptr);displayBitmap=CreateDIBSection(displayDC,&info,DIB_RGB_COLORS,(void**)&displayPixels,nullptr,0);
  if(!displayDC || !displayBitmap){FreeWallpaper();return false;}
  displayPrevious=(HBITMAP)SelectObject(displayDC,displayBitmap);
  wallpaperSolid=true;
  COLORREF base=GetSysColor(COLOR_DESKTOP);
  wallpaperColor=0xff000000|(GetRValue(base)<<16)|(GetGValue(base)<<8)|GetBValue(base);
  CompositeRain(true);
 }
 const auto now=GetTickCount64();
 if(background.valid()) {
  if(background.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return true;
  try {
   auto frame=background.get();
   if(!wallpaperPending && frame.ready) {
    wallpaperColor=frame.color;
    wallpaperSolid=frame.image.empty();
    wallpaperPixels=std::move(frame.image);
    CompositeRain(true);
   } else if(!frame.ready){wallpaperPending=true;reloadAfter=now+1000;}
  } catch(...) {wallpaperPending=true;reloadAfter=now+2000;}
 }
 if(wallpaperPending && now>=reloadAfter) {
  auto job=std::make_unique<WallpaperTask>([rect=bounds]{return DecodeDesktop(rect);});
  auto result=job->get_future();
  if(!TrySubmitThreadpoolCallback(LoadDesktop,job.get(),nullptr)){reloadAfter=now+1000;return false;}
  job.release();
  background=std::move(result);
  wallpaperPending=false;
 }
 return true;
}
