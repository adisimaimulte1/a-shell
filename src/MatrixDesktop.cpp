#define _WIN32_WINNT 0x0A00
#define WINVER 0x0A00
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wtsapi32.h>
#include <vector>
#include <string>
#include <cstdio>
#include <cstdint>
#include <algorithm>
#include <cmath>
#include <limits>
#include <list>
#include <thread>
#include <atomic>
#include <mutex>
#include <future>
#include <memory>
#include <shellscalingapi.h>

static std::wstring AShellRootPath() {
 wchar_t path[32768]{};
 DWORD count=GetModuleFileNameW(nullptr,path,static_cast<DWORD>(_countof(path)));
 if(!count || count>=_countof(path))return L"";
 std::wstring value(path,count);
 auto binSlash=value.find_last_of(L"\\/");
 if(binSlash==std::wstring::npos)return L"";
 value.resize(binSlash); // ...\\A-Shell\\bin
 auto rootSlash=value.find_last_of(L"\\/");
 if(rootSlash==std::wstring::npos)return L"";
 value.resize(rootSlash); // ...\\A-Shell
 return value;
}
static bool AShellFileExists(const std::wstring& path) {
 DWORD attrs=GetFileAttributesW(path.c_str());
 return attrs!=INVALID_FILE_ATTRIBUTES && !(attrs&FILE_ATTRIBUTE_DIRECTORY);
}
static std::string AShellReadSmallFile(const std::wstring& path) {
 HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
 if(file==INVALID_HANDLE_VALUE)return {};
 LARGE_INTEGER size{};
 if(!GetFileSizeEx(file,&size) || size.QuadPart<0 || size.QuadPart>1024*1024){CloseHandle(file);return {};}
 std::string bytes(static_cast<size_t>(size.QuadPart),'\0');
 DWORD read=0;
 if(!bytes.empty() && !ReadFile(file,bytes.data(),static_cast<DWORD>(bytes.size()),&read,nullptr)){CloseHandle(file);return {};}
 CloseHandle(file);bytes.resize(read);return bytes;
}
static bool AShellReadJsonBool(const std::string& json,const char* key,bool fallback) {
 std::string token="\""+std::string(key)+"\"";
 auto pos=json.find(token);if(pos==std::string::npos)return fallback;
 pos=json.find(':',pos+token.size());if(pos==std::string::npos)return fallback;
 ++pos;while(pos<json.size() && (json[pos]==' '||json[pos]=='\t'||json[pos]=='\r'||json[pos]=='\n'))++pos;
 if(json.compare(pos,4,"true")==0)return true;
 if(json.compare(pos,5,"false")==0)return false;
 return fallback;
}
static bool AShellShouldAutoStartRain() {
 const auto root=AShellRootPath();if(root.empty())return false;
 const auto runtime=root+L"\\state\\runtime-state.json";
 bool active=false;
 if(AShellFileExists(runtime))active=AShellReadJsonBool(AShellReadSmallFile(runtime),"active",false);
 else active=AShellFileExists(root+L"\\state\\applied.txt"); // legacy installs
 if(!active)return false;
 const auto features=root+L"\\state\\features.json";
 if(!AShellFileExists(features))return true; // v1/v2 default
 return AShellReadJsonBool(AShellReadSmallFile(features),"rain",true);
}

// Only the primary controller accepts commands. The second message loop owns
// the external windows so their creation, GDI setup and paints cannot queue
// behind or interrupt primary frames. Never pass RainSurface pointers across.
static std::atomic<HWND> secondaryController{nullptr};
static std::atomic<bool> secondaryFinished{true};
static std::atomic<bool> closing{false};
static thread_local bool secondary=false;
static thread_local HWND control, parent, icons;
static thread_local bool locked=false, desktopAvailable=true;
static thread_local bool disconnected=false, suspended=false;
static thread_local bool layoutPending=false, notificationsRegistered=false;
static thread_local UINT timerInterval=0;
static thread_local ULONGLONG nextDesktopCheck=0, nextAttach=0, nextRegistration=0;
static thread_local unsigned attachCount=0;
static thread_local bool draining=false;
static ULONGLONG started;
static thread_local uint32_t accent=0xD65A00;
static thread_local bool rainbow=false;
static thread_local bool purpleOrange=false;
static constexpr uint32_t kPurple=0x7B5AC6;
static constexpr uint32_t kOrange=0xD65A00;
static UINT accentMessage=0;
static bool ParseAccent(const wchar_t* text,uint32_t& result) {
 if(!text || wcslen(text)!=6)return false;
 uint32_t value=0;
 for(int i=0;i<6;i++) {
  wchar_t c=text[i]; unsigned digit;
  if(c>=L'0' && c<=L'9')digit=c-L'0';
  else if(c>=L'a' && c<=L'f')digit=c-L'a'+10;
  else if(c>=L'A' && c<=L'F')digit=c-L'A'+10;
  else return false;
  value=(value<<4)|digit;
 }
 result=value; return true;
}
static void Log(const wchar_t* message);
struct MonitorLayout {
 std::wstring device;
 RECT bounds;
 int cell;
};
static BOOL CALLBACK CollectMonitor(HMONITOR monitor,HDC,LPRECT,LPARAM data) {
 MONITORINFOEXW info{};
 info.cbSize=sizeof(info);
 if(!GetMonitorInfoW(monitor,&info))return FALSE;
 if(((info.dwFlags&MONITORINFOF_PRIMARY)!=0)==secondary)return TRUE;
 // Use this display's effective scale, even when Explorer spans mixed DPIs.
 UINT x=96,y=96;
 using DpiFn=HRESULT(WINAPI*)(HMONITOR,MONITOR_DPI_TYPE,UINT*,UINT*);
 static auto dpi=reinterpret_cast<DpiFn>(GetProcAddress(
    LoadLibraryExW(L"shcore.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32),"GetDpiForMonitor"));
 if(!dpi || FAILED(dpi(monitor,MDT_EFFECTIVE_DPI,&x,&y)))x=GetDpiForSystem();
 auto& layout=*reinterpret_cast<std::vector<MonitorLayout>*>(data);
 layout.push_back({info.szDevice,info.rcMonitor,std::max(14,MulDiv(14,x,96))});
 return TRUE;
}

// Stable addresses are required because each child keeps a pointer in GWLP_USERDATA.
struct WallpaperFrame {
 std::vector<uint32_t> image;
 uint32_t color=0xff000000;
 bool ready=false;
};
struct RainSurface {
 std::wstring device;
 RECT bounds{};
 HWND wall=nullptr;
 HDC dc=nullptr,displayDC=nullptr;
 HBITMAP bitmap=nullptr,previous=nullptr,displayBitmap=nullptr,displayPrevious=nullptr;
 uint32_t *pixels=nullptr,*displayPixels=nullptr;
 int width=0,height=0,cell=0;
 ULONGLONG lastFrame=0,nextReport=0,maximumGap=0,frameCount=0;
 unsigned resetCount=0;
 std::vector<double> drops;
 std::vector<uint32_t> activePixels,wallpaperPixels;
 std::vector<std::vector<unsigned char>> masks;
 bool wallpaperSolid=false,wallpaperPending=true;
 std::future<WallpaperFrame> background;
 ULONGLONG reloadAfter=0;
 uint32_t wallpaperColor=0xff000000,rng=1;
 RainSurface()=default;
 RainSurface(const RainSurface&)=delete;
 RainSurface& operator=(const RainSurface&)=delete;
 ~RainSurface(){if(wall)DestroyWindow(wall);FreeSurface();}
 uint32_t WallpaperPixel(uint32_t index) const;
 void CompositeRain(bool clear=false);
 void FreeWallpaper();
 bool ReloadWallpaper();
 bool InsideHeart(double pixelX,double pixelY);
 uint32_t PurpleOrangeColor(double pixelX,double pixelY);
 void Recolor();
 unsigned Random();
 void FreeSurface();
 void ResetAnimation(const wchar_t* reason);
 bool EnsureSurface(int newWidth,int newHeight,int newCell);
 void Advance(double elapsedMs);
 void Draw();
 bool SyncLayout(const RECT& desktop,int newCell);
};
static thread_local std::list<RainSurface> screens;
static void RefreshWallpapers(){
 // Coalesce bursts of desktop notifications. Continue showing the current frame.
 for(auto& screen:screens){
  screen.wallpaperPending=true;
  screen.reloadAfter=GetTickCount64()+300;
 }
}
static void ResumeClocks(){for(auto& screen:screens)screen.lastFrame=GetTickCount64();}
#include "Wallpaper.h"
static uint32_t RainbowColor(size_t column,int row) {
 // Give every glyph its own hue. The small per-cell step produces one smooth
 // spectrum down a stream, while the column offset prevents flat color bands.
 const int wrappedRow=row<0?0:row;
 const unsigned phase=static_cast<unsigned>((wrappedRow*21+column*7)%1530);
 const unsigned segment=phase/255, step=phase%255;
 switch(segment) {
  case 0:return (255u<<16)|(step<<8);
  case 1:return ((255-step)<<16)|(255u<<8);
  case 2:return (255u<<8)|step;
  case 3:return ((255-step)<<8)|255u;
  case 4:return (step<<16)|255u;
  default:return (255u<<16)|(255-step);
 }
}
bool RainSurface::InsideHeart(double pixelX,double pixelY) {
 // A large, centered implicit heart. Normalize X and Y independently so the
 // silhouette remains balanced on ultrawide and portrait displays.
 if(width<=0 || height<=0)return false;
 const double x=(pixelX-width*0.5)/(width*0.215);
 const double y=(height*0.49-pixelY)/(height*0.285);
 const double q=x*x+y*y-1.0;
 return q*q*q-x*x*y*y*y<=0.0;
}
uint32_t RainSurface::PurpleOrangeColor(double pixelX,double pixelY) {
 return InsideHeart(pixelX,pixelY)?kOrange:kPurple;
}
static void ReadAccent() {
 wchar_t path[MAX_PATH]{};GetModuleFileNameW(nullptr,path,MAX_PATH);
 auto slash=wcsrchr(path,L'\\');if(slash)wcscpy(slash+1,L"..\\state\\accent-color.txt");
 uint32_t next=0xD65A00;bool nextRainbow=false,nextPurpleOrange=false;
 FILE* file=_wfopen(path,L"rb");
 if(file) {
  char bytes[16]{};size_t count=fread(bytes,1,sizeof(bytes),file);fclose(file);
  if(count==7 && !memcmp(bytes,"RAINBOW",7)){next=0xFFFFFF;nextRainbow=true;}
  else if(count==13 && !memcmp(bytes,"PURPLE_ORANGE",13)){next=kPurple;nextPurpleOrange=true;}
  else if(count==6){wchar_t value[7]{};for(int i=0;i<6;i++)value[i]=static_cast<unsigned char>(bytes[i]);ParseAccent(value,next);}
 }
 if(next==accent && nextRainbow==rainbow && nextPurpleOrange==purpleOrange)return;
 accent=next;rainbow=nextRainbow;purpleOrange=nextPurpleOrange;GdiFlush();
 wchar_t report[64];
 if(rainbow)wcscpy(report,L"Live accent: RAINBOW");
 else if(purpleOrange)wcscpy(report,L"Live accent: PURPLE_ORANGE");
 else swprintf(report,64,L"Live accent: #%06X",accent);
 for(auto& screen:screens)screen.Recolor();
 Log(report);
}
void RainSurface::Recolor() {
 // Recolor existing trails without changing stream positions or their opacity.
 for(auto index:activePixels) {
  unsigned a=pixels[index]>>24;
  uint32_t color=rainbow?RainbowColor((index%width)/std::max(1,cell),static_cast<int>(index/width)/std::max(1,cell)):
                 purpleOrange?PurpleOrangeColor(index%width,index/width):accent;
  pixels[index]=(a<<24)|((((color>>16)&255)*a/255)<<16)|((((color>>8)&255)*a/255)<<8)|((color&255)*a/255);
 }
 // Only lit pixels changed. Let the message loop present both screens together
 // as soon as the controller acknowledges the new accent to the caller.
 CompositeRain(); if(IsWindow(wall))InvalidateRect(wall,nullptr,FALSE);
}
unsigned RainSurface::Random() { rng^=rng<<13; rng^=rng>>17; rng^=rng<<5; return rng; }
static void Log(const wchar_t* message) {
 static std::mutex logLock;
 std::lock_guard<std::mutex> guard(logLock);
 wchar_t path[MAX_PATH]; GetModuleFileNameW(nullptr,path,MAX_PATH);
 auto slash=wcsrchr(path,L'\\'); if(slash) wcscpy(slash+1,L"MatrixDesktop.log");
 WIN32_FILE_ATTRIBUTE_DATA info{};
 if(GetFileAttributesExW(path,GetFileExInfoStandard,&info) && (info.nFileSizeHigh || info.nFileSizeLow>262144)) DeleteFileW(path);
 FILE* f=_wfopen(path,L"a"); if(!f)return;
 SYSTEMTIME t; GetLocalTime(&t);
 fwprintf(f,L"%04d-%02d-%02d %02d:%02d:%02d.%03d pid=%lu +%llu ms %ls\n",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,GetCurrentProcessId(),GetTickCount64()-started,message); fclose(f);
}
static bool DesktopReady() {
 HDESK desk=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
 if(!desk)return false;
 wchar_t name[128]{}; DWORD needed;
 bool ready=GetUserObjectInformationW(desk,UOI_NAME,name,sizeof(name),&needed)&&!wcscmp(name,L"Default");
 CloseDesktop(desk); return ready;
}
static BOOL CALLBACK FindLegacy(HWND hwnd,LPARAM result) {
 if(FindWindowExW(hwnd,nullptr,L"SHELLDLL_DefView",nullptr)) {
  *(HWND*)result=FindWindowExW(nullptr,hwnd,L"WorkerW",nullptr);
  return FALSE;
 } return TRUE;
}
void RainSurface::FreeSurface() {
 GdiFlush();
 FreeWallpaper();
 if(dc) { SelectObject(dc,previous); DeleteObject(bitmap); DeleteDC(dc); }
 dc=nullptr; bitmap=nullptr; pixels=nullptr;
 activePixels.clear();
}
void RainSurface::ResetAnimation(const wchar_t* reason) {
 GdiFlush();
 if(pixels)memset(pixels,0,size_t(width)*height*4);
 activePixels.clear();
 drops.resize((width+cell-1)/cell);
 // Preserve the explicitly requested random opening.
 // The per-frame generation below follows the supplied script.js.
 for(auto& row:drops)row=-int(Random()%std::max(1,height/cell));
 for(size_t i=0;i<std::min(size_t(8),drops.size());i++)
  drops[Random()%drops.size()]=0;
 CompositeRain(true);
 // Publish the clean wallpaper now: clearing the DIB alone leaves DWM's last
 // presented rain frame visible when Windows uncovers the desktop at unlock.
 if(IsWindow(wall)){InvalidateRect(wall,nullptr,FALSE);UpdateWindow(wall);GdiFlush();}
 lastFrame=GetTickCount64(); ++resetCount; Log(reason);
}
bool RainSurface::EnsureSurface(int newWidth,int newHeight,int newCell) {
 if(pixels && width==newWidth && height==newHeight && cell==newCell)return true;
 if(newWidth<=0 || newHeight<=0 || uint64_t(newWidth)*newHeight>64000000)return false;
 const bool preserve=pixels!=nullptr;
 const int oldWidth=width,oldHeight=height,oldCell=cell;
 const auto oldDrops=drops;
 std::vector<uint32_t> oldPixels;
 if(preserve){GdiFlush();oldPixels.assign(pixels,pixels+size_t(width)*height);}
 FreeSurface();
 width=newWidth; height=newHeight; cell=newCell;
 BITMAPINFO bi{}; bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
 bi.bmiHeader.biWidth=width; bi.bmiHeader.biHeight=-height;
 bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32; bi.bmiHeader.biCompression=BI_RGB;
 dc=CreateCompatibleDC(nullptr);
 bitmap=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,(void**)&pixels,nullptr,0);
 if(!dc || !bitmap) { Log(L"DIB allocation failed"); FreeSurface(); return false; }
 previous=(HBITMAP)SelectObject(dc,bitmap);
 memset(pixels,0,size_t(width)*height*4);
 // Rasterize the glyphs once; animation only blends cached masks.
 HDC fontDC=CreateCompatibleDC(nullptr); uint32_t* glyphPixels;
 bi.bmiHeader.biWidth=cell; bi.bmiHeader.biHeight=-cell;
 HBITMAP glyphBitmap=CreateDIBSection(fontDC,&bi,DIB_RGB_COLORS,(void**)&glyphPixels,nullptr,0);
 if(!fontDC || !glyphBitmap) { if(glyphBitmap)DeleteObject(glyphBitmap); if(fontDC)DeleteDC(fontDC); FreeSurface(); return false; }
 auto oldBitmap=SelectObject(fontDC,glyphBitmap);
 HFONT font=CreateFontW(-cell,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Arial");
 auto oldFont=SelectObject(fontDC,font); SetTextColor(fontDC,RGB(255,255,255)); SetBkColor(fontDC,0);
 const wchar_t* chars=L"゠アイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレワヰヱヲンヺ・ーヽヿ0123456789";
 masks.clear();
 for(const wchar_t* c=chars;*c;c++) {
  memset(glyphPixels,0,cell*cell*4); SetTextAlign(fontDC,TA_LEFT|TA_BASELINE); TextOutW(fontDC,0,cell,c,1); GdiFlush();
  std::vector<unsigned char> mask(cell*cell);
  for(int i=0;i<cell*cell;i++) mask[i]=(unsigned char)(glyphPixels[i]&255);
  masks.push_back(std::move(mask));
 }
 SelectObject(fontDC,oldFont); DeleteObject(font); SelectObject(fontDC,oldBitmap); DeleteObject(glyphBitmap); DeleteDC(fontDC);
 activePixels.reserve(size_t(width)*height/8);
 if(!preserve)ResetAnimation(L"Animation initialized for new surface");
 else {
  drops.resize((width+cell-1)/cell);
  for(size_t col=0;col<drops.size();col++) {
   size_t oldCol=col*cell/oldCell;
   drops[col]=oldCol<oldDrops.size()?oldDrops[oldCol]*oldCell/cell:-(int)(Random()%std::max(1,height/cell));
  }
  for(int y=0;y<std::min(height,oldHeight);y++)for(int x=0;x<std::min(width,oldWidth);x++) {
   uint32_t p=oldPixels[size_t(y)*oldWidth+x];
   if(p){uint32_t index=uint32_t(size_t(y)*width+x);pixels[index]=p;activePixels.push_back(index);}
  }
  lastFrame=GetTickCount64();Log(L"Surface resized; existing rain preserved");
 }
 return true;
}
void RainSurface::Advance(double elapsedMs) {
 if(!pixels || elapsedMs<=0)return;
 // Original frame loop: fade once, draw, increment, then random reset.
 // Rebuild color tables only when the accent changes, not every frame.
 static thread_local uint32_t cachedAccent=~uint32_t(0), fade[256], ink[256];
 if(!rainbow && cachedAccent!=accent) {
  for(unsigned i=0;i<256;++i) {
   ink[i]=(i<<24)|((((accent>>16)&255)*i/255)<<16)|
          ((((accent>>8)&255)*i/255)<<8)|((accent&255)*i/255);
   unsigned a=static_cast<unsigned>(i*0.95);
   fade[i]=a<3?0:((a<<24)|((((accent>>16)&255)*a/255)<<16)|
             ((((accent>>8)&255)*a/255)<<8)|((accent&255)*a/255));
  }
  cachedAccent=accent;
 }
 size_t kept=0;
 for(uint32_t index:activePixels) {
  uint32_t p=pixels[index];
  if(rainbow || purpleOrange){
   unsigned a=p>>24, nextA=static_cast<unsigned>(a*0.95);
   const unsigned nextR=static_cast<unsigned>(((p>>16)&255)*0.95);
   const unsigned nextG=static_cast<unsigned>(((p>>8)&255)*0.95);
   const unsigned nextB=static_cast<unsigned>((p&255)*0.95);
   pixels[index]=nextA<3?0:((nextA<<24)|(nextR<<16)|(nextG<<8)|nextB);
  } else pixels[index]=fade[p>>24];
  if(pixels[index])activePixels[kept++]=index;
  else if(displayPixels)displayPixels[index]=WallpaperPixel(index);
 }
 activePixels.resize(kept);
 for(size_t col=0;col<drops.size();col++) {
  int row=static_cast<int>(drops[col]);
  int x=int(col)*cell;
  // Original clears the cell below the alphabetic glyph baseline.
  // Clear to transparent rather than painting its opaque dark rectangle.
  for(int yy=std::max(0,row*cell);yy<std::min(height,(row+1)*cell);yy++)
   for(int xx=x;xx<std::min(width,x+cell);xx++) {
    const auto index=size_t(yy)*width+xx;
    if(pixels[index] && displayPixels)displayPixels[index]=WallpaperPixel(uint32_t(index));
    pixels[index]=0;
   }
  auto& mask=masks[Random()%masks.size()];
  int y=(row-1)*cell;
  if(y>=0 && y<height) {

   const uint32_t streamColor=rainbow?RainbowColor(col,row-1):
                              purpleOrange?PurpleOrangeColor(x+cell*0.5,y+cell*0.5):accent;
   for(int yy=0;yy<cell && y+yy<height;yy++) for(int xx=0;xx<cell && x+xx<width;xx++) {
    unsigned a=mask[yy*cell+xx]; if(!a)continue;
    const uint32_t index=uint32_t(size_t(y+yy)*width+x+xx);
    auto& p=pixels[index]; unsigned inv=255-a;
    if(!p){activePixels.push_back(index);p=(rainbow || purpleOrange)?((a<<24)|((((streamColor>>16)&255)*a/255)<<16)|((((streamColor>>8)&255)*a/255)<<8)|((streamColor&255)*a/255)):ink[a];continue;}
    unsigned oa=a+((p>>24)*inv)/255;
    unsigned r=(((streamColor>>16)&255)*a+((p>>16)&255)*inv)/255;
    unsigned g=(((streamColor>>8)&255)*a+((p>>8)&255)*inv)/255;
    unsigned b=((streamColor&255)*a+(p&255)*inv)/255;
    p=(oa<<24)|(r<<16)|(g<<8)|b;
   }
  }
  ++drops[col];
  if(!draining && drops[col]*cell>height && double(Random())/4294967296.0>0.975)drops[col]=0;
 }
 activePixels.erase(std::remove_if(activePixels.begin(),activePixels.end(),[this](uint32_t i){return !pixels[i];}),activePixels.end());

}
void RainSurface::Draw() {
 if(!pixels || !wall)return;
 const ULONGLONG now=GetTickCount64();
 const ULONGLONG elapsed=lastFrame?now-lastFrame:0;
 lastFrame=now;
 // Complete any batched GDI reads before modifying the DIB on this thread.
 GdiFlush();
 if(wallpaperPending || background.valid() || !displayDC)ReloadWallpaper();
 // Keep the last frame across a compositor stall; never advance invisible frames.
 if(elapsed<=150)Advance(static_cast<double>(elapsed));
 CompositeRain();
 InvalidateRect(wall,nullptr,FALSE); UpdateWindow(wall);
 maximumGap=std::max(maximumGap,elapsed); ++frameCount;
 if(now>=nextReport) {
  wchar_t status[200]; swprintf(status,200,L"Rendering: frames=%llu activePixels=%llu maxGap=%llu ms attaches=%u resets=%u monitor=%ls",frameCount,(unsigned long long)activePixels.size(),maximumGap,attachCount,resetCount,device.c_str()); Log(status);
  nextReport=now+60000; maximumGap=0; frameCount=0;
 }
}
static LRESULT CALLBACK WallProc(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
 if(msg==WM_NCCREATE)SetWindowLongPtrW(hwnd,GWLP_USERDATA,
    reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
 auto* screen=reinterpret_cast<RainSurface*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
 if(!screen)return DefWindowProcW(hwnd,msg,w,l);
 HDC displayDC=screen->displayDC;
 if(msg==WM_PAINT) { PAINTSTRUCT ps; HDC target=BeginPaint(hwnd,&ps); if(displayDC)BitBlt(target,ps.rcPaint.left,ps.rcPaint.top,ps.rcPaint.right-ps.rcPaint.left,ps.rcPaint.bottom-ps.rcPaint.top,displayDC,ps.rcPaint.left,ps.rcPaint.top,SRCCOPY); EndPaint(hwnd,&ps); return 0; }
 if(msg==WM_NCDESTROY){screen->wall=nullptr;SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);}
 if(msg==WM_NCHITTEST)return HTTRANSPARENT;
 if(msg==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
 if(msg==WM_ERASEBKGND)return 1;
 return DefWindowProcW(hwnd,msg,w,l);
}
bool RainSurface::SyncLayout(const RECT& desktop,int newCell) {
 RECT actual{};
 const int w=desktop.right-desktop.left, h=desktop.bottom-desktop.top;
 // Explorer can move the host after WM_DISPLAYCHANGE. Compare in screen
 // coordinates so monitors left of or above the primary work as well.
 if(wall && GetParent(wall)!=parent)DestroyWindow(wall);
 const bool aligned=wall && GetWindowRect(wall,&actual) && EqualRect(&actual,&desktop);
 if(!EqualRect(&bounds,&desktop)){bounds=desktop;wallpaperPending=true;}
 if(aligned && pixels && width==w && height==h && cell==newCell)return true;
 POINT origin{desktop.left,desktop.top};
 if(!ScreenToClient(parent,&origin) || !EnsureSurface(w,h,newCell))return false;
 wallpaperPending=true;
 if(!wall) {
  wall=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,
    L"MatrixDesktopLayer",L"Matrix Desktop",WS_CHILD,origin.x,origin.y,w,h,parent,nullptr,GetModuleHandleW(nullptr),this);
  if(!wall)return false;
  if(!SetLayeredWindowAttributes(wall,0,255,LWA_ALPHA)){DestroyWindow(wall);return false;}
  ++attachCount;
  lastFrame=GetTickCount64();Draw();
  if(!SetWindowPos(wall,icons?icons:HWND_TOP,origin.x,origin.y,w,h,SWP_NOACTIVATE|SWP_SHOWWINDOW)){
   DestroyWindow(wall);return false;
  }
  wchar_t message[240];
  swprintf(message,240,L"Desktop attached; child=%p parent=%p monitor=%ls origin=%ld,%ld cell=%d size=%dx%d",
           wall,parent,device.c_str(),desktop.left,desktop.top,cell,w,h);
  Log(message);
  return true;
 }
 return aligned || SetWindowPos(wall,nullptr,origin.x,origin.y,w,h,SWP_NOACTIVATE|SWP_NOZORDER);
}
// Explorer can shift its entire desktop after WM_DISPLAYCHANGE. Keep existing
// children anchored in physical screen space independently of layout discovery.
static void AnchorLayers() {
 if(!parent)return;
 POINT host{};
 if(!ClientToScreen(parent,&host))return;
 for(auto& s:screens) {
  RECT actual{};
  if(!s.wall || !GetWindowRect(s.wall,&actual))continue;
  if(actual.left==s.bounds.left && actual.top==s.bounds.top)continue;
  SetWindowPos(s.wall,nullptr,s.bounds.left-host.x,s.bounds.top-host.y,0,0,
               SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOOWNERZORDER);
 }
}
static thread_local HWINEVENTHOOK hostWatcher=nullptr;
static thread_local ULONGLONG trackHostUntil=0;
static void TrackHostTransition() {
 AnchorLayers();
 // Some Explorer builds do not emit a location event for every intermediate
 // position. Only sample at high frequency during the short mode switch.
 trackHostUntil=GetTickCount64()+1500;
 SetTimer(control,2,16,nullptr);
}
static void CALLBACK HostMoved(HWINEVENTHOOK,DWORD,HWND window,LONG object,LONG child,DWORD,DWORD) {
 if(window==parent && object==OBJID_WINDOW && child==CHILDID_SELF)
  AnchorLayers();
}
static bool ApplyLayout(const std::vector<MonitorLayout>& layout) {
 // A transient enumeration failure must not tear down the desktop.
 if(layout.empty())return false;
 bool ok=true;
 for(const auto& monitor:layout) {
  auto it=std::find_if(screens.begin(),screens.end(),[&](const RainSurface& s){return s.device==monitor.device;});
  if(it==screens.end()) {
   screens.emplace_back();it=std::prev(screens.end());
   it->device=monitor.device;
   it->rng=GetTickCount();
   for(auto c:it->device)it->rng=(it->rng^c)*16777619u;
   if(!it->rng)it->rng=1;
  }
  if(!it->SyncLayout(monitor.bounds,monitor.cell))ok=false;
 }
 screens.remove_if([&](const RainSurface& s){
  return std::none_of(layout.begin(),layout.end(),[&](const MonitorLayout& m){return m.device==s.device;});
 });
 return ok;
}
static bool SyncMonitors() {
 std::vector<MonitorLayout> layout;
 if(secondary) {
  if(!EnumDisplayMonitors(nullptr,nullptr,CollectMonitor,reinterpret_cast<LPARAM>(&layout)))return false;
  if(layout.empty()){screens.clear();return true;}
 } else {
  // Avoid enumerating or querying DPI for a newly connected monitor here.
  auto main=MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY);
  if(!main || !CollectMonitor(main,nullptr,nullptr,reinterpret_cast<LPARAM>(&layout)))return false;
 }
 return ApplyLayout(layout);
}
static bool Attach() {
 if(!DesktopReady())return false;
 HWND progman=FindWindowW(L"Progman",nullptr); if(!progman)return false;
 DWORD_PTR ignored;
 if(!secondary)SendMessageTimeoutW(progman,0x052C,0xD,1,SMTO_ABORTIFHUNG,200,&ignored);
 icons=FindWindowExW(progman,nullptr,L"SHELLDLL_DefView",nullptr);
 bool raised=(GetWindowLongPtrW(progman,GWL_EXSTYLE)&WS_EX_NOREDIRECTIONBITMAP)!=0;
 if(raised) { if(!icons)return false; parent=progman; }
 else { parent=nullptr; EnumWindows(FindLegacy,(LPARAM)&parent); if(!parent)return false; }
 if(!raised)icons=nullptr;
 if(hostWatcher)UnhookWinEvent(hostWatcher);
 DWORD pid=0;
 DWORD tid=GetWindowThreadProcessId(parent,&pid);
 hostWatcher=tid?SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_LOCATIONCHANGE,
   nullptr,HostMoved,pid,tid,WINEVENT_OUTOFCONTEXT):nullptr;
 return SyncMonitors();
}
static void SetInterval(UINT interval) {
 if(timerInterval!=interval) {SetTimer(control,1,interval,nullptr); timerInterval=interval;}
}
static void SessionChanged(WPARAM event) {
 if(event==WTS_SESSION_LOCK) {
  locked=true;
  // Prepare the new sequence while the secure desktop is covering us. Resetting
  // after UNLOCK lets one or two frames of the old rain escape before the reset.
  for(auto& screen:screens)if(screen.pixels)screen.ResetAnimation(L"Fresh animation prepared while session locked");
  SetInterval(250); Log(L"Session paused; fresh rain prepared for unlock");
 } else if(event==WTS_SESSION_UNLOCK) {
  locked=false; nextDesktopCheck=0; SetInterval(50);
 } else if(event==WTS_CONSOLE_DISCONNECT || event==WTS_REMOTE_DISCONNECT) {
  disconnected=true;SetInterval(250);
 } else if(event==WTS_CONSOLE_CONNECT || event==WTS_REMOTE_CONNECT) {
  disconnected=false;ResumeClocks();nextDesktopCheck=0;SetInterval(50);
 }
}
static bool CanPresent(const RainSurface& screen) {
 if(!screen.wall || !IsWindowVisible(screen.wall))return false;
 RECT window{},host{};
 return GetWindowRect(screen.wall,&window) && EqualRect(&window,&screen.bounds) &&
        GetWindowRect(parent,&host) && host.left<=window.left && host.top<=window.top &&
        host.right>=window.right && host.bottom>=window.bottom;
}
static void FinishDrain(bool done) {
 if(secondary){secondaryFinished=done;return;}
 if(done && secondaryFinished.load())PostMessageW(control,WM_CLOSE,0,0);
}
static void Tick() {
 const ULONGLONG now=GetTickCount64();
 PollWallpaper(now);
 if(!notificationsRegistered && now>=nextRegistration) {
  notificationsRegistered=WTSRegisterSessionNotification(control,NOTIFY_FOR_THIS_SESSION)!=FALSE;
  nextRegistration=now+1000;
 }
 const bool checkDesktop=now>=nextDesktopCheck;
 if(checkDesktop) {
  bool ready=DesktopReady();
  if(!desktopAvailable && ready)ResumeClocks();
  desktopAvailable=ready;
  nextDesktopCheck=now+250;
 }
 if(locked || disconnected || suspended || !desktopAvailable) {if(draining)FinishDrain(true);ResumeClocks(); SetInterval(250); return;}
 if(secondary && screens.empty() && GetSystemMetrics(SM_CMONITORS)<2) {
  if(draining)FinishDrain(true);
  SetInterval(250);return;
 }
 if(draining && screens.empty()){FinishDrain(true);return;}
 if(!IsWindow(parent) || (!secondary && screens.empty()) || (icons && !IsWindow(icons))) {
  if(now>=nextAttach){Attach();nextAttach=now+100;}
  SetInterval(100);return;
 }
 AnchorLayers();
 if(layoutPending || checkDesktop) {
  layoutPending=false;
  if(!SyncMonitors())layoutPending=true;
 }
 SetInterval(50);
 // Don't simulate through a hidden or displaced desktop. During a mode
 // switch wait for the compositor, never convert a stall into catch-up steps.
 const bool switching=now<trackHostUntil;
 bool finished=true;
 for(auto& s:screens) {
  if(!s.wall){layoutPending=true;continue;}
  if(switching && !draining && !CanPresent(s)){s.lastFrame=now;continue;}
  s.Draw();
  if(!s.activePixels.empty())finished=false;
 }
 if(draining)FinishDrain(finished);
}
// Serialize slow shell broadcasts, collapsing bursts into one final refresh.
// The CLI waits only for the actual renderer acknowledgement.
static std::atomic<unsigned> colorRequests{0};
static void BroadcastAccent() {
 DWORD_PTR ignored=0;
 SendMessageTimeoutW(HWND_BROADCAST,WM_SETTINGCHANGE,0,reinterpret_cast<LPARAM>(L"ImmersiveColorSet"),
                     SMTO_ABORTIFHUNG,150,&ignored);
}
static void CALLBACK NotifyAccent(PTP_CALLBACK_INSTANCE,void*) {
 unsigned batch;
 do {
  batch=colorRequests.load();
  BroadcastAccent();
 } while(colorRequests.fetch_sub(batch)!=batch);
}
static bool QueueAccent() {
 if(colorRequests.fetch_add(1))return true;
 if(TrySubmitThreadpoolCallback(NotifyAccent,nullptr,nullptr))return true;
 colorRequests=0;return false;
}
static LRESULT CALLBACK ControlProc(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
 if(accentMessage && msg==accentMessage) {
  if(!secondary)if(HWND peer=secondaryController.load())PostMessageW(peer,msg,0,0);
  ReadAccent();
  const bool queued=!secondary && w==1 && QueueAccent();
  return static_cast<LRESULT>(accent+1)+(queued?0x02000000:0);
 }
 switch(msg) {
 case WM_SETTINGCHANGE: ReadAccent(); if(w==SPI_SETDESKWALLPAPER || !l || !wcscmp((const wchar_t*)l,L"Control Panel\\Desktop"))RefreshWallpapers();return 0;
 case WM_THEMECHANGED: nextWallpaperPoll=0;return 0;
 case WM_APP+10:
  if(!secondary)if(HWND peer=secondaryController.load()){
   secondaryFinished=false;
   if(!PostMessageW(peer,WM_APP+10,0,0))secondaryFinished=true;
  }
  draining=true;
  for(auto& s:screens)if(s.cell)for(auto& row:s.drops)if(row<=0)row=s.height/s.cell+2;
  if(locked || disconnected || suspended || !desktopAvailable || screens.empty())FinishDrain(true);
  Log(L"Finishing existing rain; new streams disabled");return 0;
  case WM_APP+11:
   if(!secondary)if(HWND peer=secondaryController.load())PostMessageW(peer,msg,0,0);
   // Keep the bitmap and every in-flight column. Off-screen columns restart
   // through the original random reset rule on subsequent frames.
   if(draining){draining=false;Log(L"Rain resumed; existing streams and trails preserved");}return 0;
 case WM_APP+12:
  AnchorLayers();
  return 0;
 case WM_TIMER:
  if(w==1)Tick();
  if(w==2) {
   AnchorLayers();
   if(GetTickCount64()>=trackHostUntil)KillTimer(control,2);
  }
  return 0;
 case WM_WTSSESSION_CHANGE: SessionChanged(w); return 0;
 case WM_DISPLAYCHANGE:
 case WM_DPICHANGED:
  TrackHostTransition();
  nextDesktopCheck=0;SetInterval(50);
  layoutPending=true;RefreshWallpapers();return 0;
 case WM_POWERBROADCAST:
  if(w==PBT_APMSUSPEND) {suspended=true;SetInterval(250);}
  if(w==PBT_APMRESUMEAUTOMATIC || w==PBT_APMRESUMESUSPEND) {suspended=false;ResumeClocks();nextDesktopCheck=0;}
  return TRUE;
 case WM_CLOSE: DestroyWindow(hwnd); return 0;
 case WM_DESTROY:
  KillTimer(hwnd,1);KillTimer(hwnd,2);
  if(hostWatcher){UnhookWinEvent(hostWatcher);hostWatcher=nullptr;}
  if(secondary){secondaryController=nullptr;secondaryFinished=true;}
  else {
   closing=true;
   if(HWND peer=secondaryController.load())PostMessageW(peer,WM_CLOSE,0,0);
  }
  screens.clear(); PostQuitMessage(0); return 0;
 }
 return DefWindowProcW(hwnd,msg,w,l);
}
static void RenderExternal(HINSTANCE instance) {
 secondary=true;
 CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
 control=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"MatrixDesktopExternalController",L"",
   WS_POPUP,0,0,0,0,nullptr,nullptr,instance,nullptr);
 if(control) {
  secondaryController=control;
  ReadAccent();
  if(closing.load())DestroyWindow(control);
  else SetInterval(50);
  MSG msg;
  while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
  if(notificationsRegistered)WTSUnRegisterSessionNotification(control);
 }
 CoUninitialize();
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR args,int) {
 started=GetTickCount64(); CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
 // Scheduled sign-in startup is state-aware. The task may remain installed while
 // A-Shell or rain is off; in that case exit before creating any desktop/window.
 if(wcsstr(args,L"--autostart") && !AShellShouldAutoStartRain())return 0;
 if(wcsstr(args,L"--drain")) { HWND other=FindWindowW(L"MatrixDesktopController",nullptr); if(other)PostMessageW(other,WM_APP+10,0,0); return 0; }
 if(wcsstr(args,L"--resume")) { HWND other=FindWindowW(L"MatrixDesktopController",nullptr); if(other)PostMessageW(other,WM_APP+11,0,0); return 0; }
 if(wcsstr(args,L"--stop")) { HWND other=FindWindowW(L"MatrixDesktopController",nullptr); if(other)PostMessageW(other,WM_CLOSE,0,0); return 0; }
 HANDLE mutex=CreateMutexW(nullptr,TRUE,L"Local\\MatrixDesktopStandalone");
 if(!mutex)return 1;
 if(GetLastError()==ERROR_ALREADY_EXISTS){CloseHandle(mutex);return 0;}
 // A wallpaper must not compete with foreground applications at startup.
 SetPriorityClass(GetCurrentProcess(),NORMAL_PRIORITY_CLASS);
 SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
 Log(L"Process entered");
 accentMessage=RegisterWindowMessageW(L"A-Shell.AccentChanged.v1"); ReadAccent();
 WNDCLASSW cls{}; cls.hInstance=instance; cls.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(1));cls.lpfnWndProc=WallProc; cls.lpszClassName=L"MatrixDesktopLayer"; RegisterClassW(&cls);
 cls.lpfnWndProc=ControlProc; cls.lpszClassName=L"MatrixDesktopController"; RegisterClassW(&cls);
 control=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,cls.lpszClassName,L"",WS_POPUP,0,0,0,0,nullptr,nullptr,instance,nullptr);
 if(!control){CloseHandle(mutex);return 1;}
 cls.lpszClassName=L"MatrixDesktopExternalController";
 if(!RegisterClassW(&cls))return 1;
 std::thread external(RenderExternal,instance);
 notificationsRegistered=WTSRegisterSessionNotification(control,NOTIFY_FOR_THIS_SESSION)!=FALSE;
 desktopAvailable=DesktopReady();
 if(desktopAvailable)Attach(); SetInterval(50);
 MSG msg; while(GetMessageW(&msg,nullptr,0,0)>0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
 closing=true;
 if(HWND peer=secondaryController.load())PostMessageW(peer,WM_CLOSE,0,0);
 external.join();
 if(notificationsRegistered)WTSUnRegisterSessionNotification(control);
 CoUninitialize();CloseHandle(mutex);return 0;
}
