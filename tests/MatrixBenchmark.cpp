// Simulation only: excludes presentation, desktop composition and driver costs.
#include "../src/MatrixDesktop.cpp"
#include <chrono>
#include <iostream>
int main() {
 auto& screen=screens.emplace_back();
 started=GetTickCount64();
 if(!screen.EnsureSurface(2880,1800,28))return 1;
 for(int i=0;i<200;i++)screen.Advance(50);
 auto begin=std::chrono::steady_clock::now();
 for(int i=0;i<1000;i++)screen.Advance(50);
 auto end=std::chrono::steady_clock::now();
 double ms=std::chrono::duration<double,std::milli>(end-begin).count()/1000;
 std::cout<<"2880x1800 simulation: "<<ms<<" ms/frame, "<<screen.activePixels.size()<<" active pixels; excludes compositor and uploads.\n";
 screen.FreeSurface();
}
