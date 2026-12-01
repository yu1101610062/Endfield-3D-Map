// Pure RGBA navigation-surface rasterizer. No process, file or game APIs.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

struct Point { double x, y; };
struct Canvas {
    uint32_t* pixels;
    int w, h;
    void polygon(const Point* ring, int n, uint32_t color) {
        double ymin = ring[0].y, ymax = ymin;
        for (int i=1; i<n; ++i) { ymin=std::min(ymin,ring[i].y); ymax=std::max(ymax,ring[i].y); }
        if(!std::isfinite(ymin)||!std::isfinite(ymax)||ymax<0||ymin>h)return;
        const int first=std::max(0, int(std::ceil(std::clamp(ymin,-1.,double(h))-.5)));
        const int last=std::min(h-1, int(std::floor(std::clamp(ymax,-1.,double(h))-.5)));
        for (int y=first; y<=last; ++y) {
            std::array<double,32> cuts; int count=0;
            const double at=y+.5;
            for (int i=0,j=n-1; i<n; j=i++) {
                const Point a=ring[j],b=ring[i];
                if ((a.y<=at && b.y>at)||(b.y<=at && a.y>at))
                    cuts[count++]=a.x+(at-a.y)*(b.x-a.x)/(b.y-a.y);
            }
            std::sort(cuts.begin(),cuts.begin()+count);
            for (int i=0; i+1<count; i+=2) {
                const int x0=std::max(0,int(std::ceil(std::clamp(cuts[i],-1.,double(w))-.5)));
                const int x1=std::min(w-1,int(std::floor(std::clamp(cuts[i+1],-1.,double(w))-.5)));
                if(x0<=x1) std::fill(pixels+size_t(y)*w+x0,pixels+size_t(y)*w+x1+1,color);
            }
        }
    }
    void line(Point a,Point b,uint32_t color) {
        // Clip before Bresenham; very long off-screen edges never walk outside the viewport.
        if(!std::isfinite(a.x)||!std::isfinite(a.y)||!std::isfinite(b.x)||!std::isfinite(b.y))return;
        const double dx=b.x-a.x,dy=b.y-a.y;
        double t0=0,t1=1;
        auto clip=[&](double p,double q) {
            if(p==0) return q>=0;
            const double r=q/p;
            if(p<0) { if(r>t1)return false; t0=std::max(t0,r); }
            else { if(r<t0)return false; t1=std::min(t1,r); }
            return true;
        };
        if(!clip(-dx,a.x)||!clip(dx,w-1-a.x)||!clip(-dy,a.y)||!clip(dy,h-1-a.y))return;
        int x0=int(std::lround(a.x+t0*dx)),y0=int(std::lround(a.y+t0*dy));
        const int x1=int(std::lround(a.x+t1*dx)),y1=int(std::lround(a.y+t1*dy));
        const int ax=std::abs(x1-x0),ay=-std::abs(y1-y0),sx=x0<x1?1:-1,sy=y0<y1?1:-1;
        int err=ax+ay;
        for (;;) {
            if(x0>=0&&x0<w&&y0>=0&&y0<h)pixels[size_t(y0)*w+x0]=color;
            if(x0==x1&&y0==y1)break;
            const int twice=err*2;
            if(twice>=ay){err+=ay;x0+=sx;}
            if(twice<=ax){err+=ax;y0+=sy;}
        }
    }
};

extern "C" __declspec(dllexport) int map_raster_version() { return 1; }

extern "C" __declspec(dllexport) int map_raster_project(
    const double* world,int64_t vertex_count,const int64_t* starts,int64_t face_count,
    const double* axes,double ground,double* xy,double* shadow,double* low,double* high,
    double* depth,int64_t* order) {
    if(!world||!starts||!axes||!xy||!shadow||!low||!high||!depth||!order||vertex_count<0||face_count<0)return -1;
    if(!std::isfinite(ground))return -4;
    for(int j=0;j<6;++j)if(!std::isfinite(axes[j]))return -4;
    for(int64_t i=0;i<vertex_count;++i) {
        const double x=world[i*3],y=world[i*3+1],z=world[i*3+2];
        if(!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(z))return -4;
        xy[i*2]=x*axes[0]+y*axes[1]+z*axes[2];
        xy[i*2+1]=x*axes[3]+y*axes[4]+z*axes[5];
        shadow[i*2]=x*axes[0]+ground*axes[1]+z*axes[2];
        shadow[i*2+1]=x*axes[3]+ground*axes[4]+z*axes[5];
    }
    const double nx=axes[1]*axes[5]-axes[2]*axes[4],ny=axes[2]*axes[3]-axes[0]*axes[5],nz=axes[0]*axes[4]-axes[1]*axes[3];
    for(int64_t f=0;f<face_count;++f) {
        const int64_t a=starts[f],b=starts[f+1];if(a<0||b>vertex_count||b-a<3)return -3;
        double sum=0;
        low[f*2]=high[f*2]=xy[a*2];low[f*2+1]=high[f*2+1]=xy[a*2+1];
        for(int64_t i=a;i<b;++i) {
            for(int j=0;j<2;++j){low[f*2+j]=std::min(low[f*2+j],xy[i*2+j]);high[f*2+j]=std::max(high[f*2+j],xy[i*2+j]);}
            sum+=world[i*3]*nx+world[i*3+1]*ny+world[i*3+2]*nz;
        }
        depth[f]=sum/(b-a);order[f]=f;
    }
    std::sort(order,order+face_count,[&](int64_t a,int64_t b){return depth[a]<depth[b]||(depth[a]==depth[b]&&a<b);});
    return 0;
}

extern "C" __declspec(dllexport) int map_raster_draw(
    uint32_t* output,int width,int height,const double* xy,const double* shadow,
    int64_t vertex_count,const int64_t* starts,int64_t face_count,
    const int64_t* selected,int64_t selected_count,
    const int64_t* edge_starts,const int64_t* edges,int64_t edge_count,
    const uint32_t* tops,const uint32_t* sides,const uint32_t* outlines,
    double sx,double sy,double low_x,double low_y,double thickness,int profile,
    const double* grid,int grid_count) {
    if(!output||!xy||!starts||!selected||!edge_starts||!tops||!sides||!outlines||
       (edge_count&&!edges)||(grid_count&&!grid)||width<1||height<1||width>16384||height>16384||
       vertex_count<0||face_count<0||selected_count<0||selected_count>face_count||edge_count<0||grid_count<0)return -1;
    if(!std::isfinite(sx)||!std::isfinite(sy)||!std::isfinite(low_x)||!std::isfinite(low_y)||
       !std::isfinite(thickness)||sx<=0||sy<=0||thickness<0)return -4;
    Canvas canvas{output,width,height};
    auto point=[&](int64_t p,const double* coordinates) {
        return Point{(coordinates[p*2]-low_x)*sx,(coordinates[p*2+1]-low_y)*sy};
    };
    for(int i=0;i<grid_count;++i) {
        Point a{(grid[i*4]-low_x)*sx,(grid[i*4+1]-low_y)*sy};
        Point b{(grid[i*4+2]-low_x)*sx,(grid[i*4+3]-low_y)*sy};
        canvas.line(a,b,0x449d947cU);
    }
    if(shadow&&!profile) {
        for(int64_t row=0;row<selected_count;++row) {
            const int64_t f=selected[row]; if(f<0||f>=face_count)return -2;
            const int64_t a=starts[f],b=starts[f+1];if(a<0||b>vertex_count||b-a<3||b-a>16)return -3;
            Point ring[16];for(int64_t p=a;p<b;++p)ring[p-a]=point(p,shadow);
            canvas.polygon(ring,int(b-a),0x41110d08U);
        }
    }
    for(int64_t row=0;row<selected_count;++row) {
        const int64_t f=selected[row]; if(f<0||f>=face_count)return -2;
        const int64_t a=starts[f],b=starts[f+1];if(a<0||b>vertex_count||b-a<3||b-a>16)return -3;
        if(edge_starts[f]<0||edge_starts[f+1]<edge_starts[f]||edge_starts[f+1]>edge_count)return -5;
        for(int64_t e=edge_starts[f];e<edge_starts[f+1];++e)
            if(edges[e*3]<a||edges[e*3]>=b||edges[e*3+1]<a||edges[e*3+1]>=b)return -5;
        Point ring[16];for(int64_t p=a;p<b;++p)ring[p-a]=point(p,xy);
        if(profile) {
            for(int i=0;i<b-a;++i)canvas.line(ring[i],ring[(i+1)%(b-a)],tops[f]);
            continue;
        }
        for(int64_t e=edge_starts[f];e<edge_starts[f+1];++e) {
            if(!edges[e*3+2])continue;
            const Point p=point(edges[e*3],xy),q=point(edges[e*3+1],xy);
            Point quad[4]={p,q,{q.x,q.y+thickness},{p.x,p.y+thickness}};
            canvas.polygon(quad,4,sides[f]);
        }
        canvas.polygon(ring,int(b-a),tops[f]);
        for(int64_t e=edge_starts[f];e<edge_starts[f+1];++e)
            canvas.line(point(edges[e*3],xy),point(edges[e*3+1],xy),outlines[f]);
    }
    return 0;
}
