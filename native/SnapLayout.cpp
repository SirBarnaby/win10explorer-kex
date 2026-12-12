#include "SnapLayout.h"
#include <algorithm>
#include <cstdlib>
#include <vector>

namespace snap {
namespace {
bool Valid(std::uint32_t share){return share>0&&share<10000;}
struct Record {DWORD size=sizeof(Record),version=1,share=DefaultShare,reserved=0;};
}
RECT Tile(const RECT& work,bool right,int row,std::uint32_t leftShare){
    if(!Valid(leftShare))leftShare=DefaultShare;
    const auto width=static_cast<std::int64_t>(work.right)-work.left;
    const LONG boundary=static_cast<LONG>(work.left+width*leftShare/10000);
    RECT result=work;
    if(right)result.left=boundary;else result.right=boundary;
    const LONG middle=static_cast<LONG>(work.top+(static_cast<std::int64_t>(work.bottom)-work.top)/2);
    if(row<0)result.bottom=middle;else if(row>0)result.top=middle;
    return result;
}
namespace {
bool Close(LONG a,LONG b,int tolerance){return std::abs(static_cast<long long>(a)-b)<=tolerance;}
LONG Overlap(LONG a0,LONG a1,LONG b0,LONG b1){return std::max<LONG>(0,std::min(a1,b1)-std::max(a0,b0));}
LONG Width(const RECT& r){return r.right-r.left;}
LONG Height(const RECT& r){return r.bottom-r.top;}
// One axis of a tile: where it starts and ends.
struct Span {LONG start,end;};
// The boundary of a slot at one end of [low, high]: the inner edge of the
// span already in that slot, otherwise the end of the spans that run edge to
// edge from the other end, so the slot fills the free space beside them.
// With `met`, a span in the slot that no other span meets (a window left in a
// corner, with a gap beside it) decides only when nothing is on the other
// side. Spans come topmost first; the first match wins.
std::optional<LONG> Boundary(LONG low,LONG high,bool atHigh,const std::vector<Span>& spans,LONG minimum,int tolerance,bool met){
    const auto slot=std::find_if(spans.begin(),spans.end(),[&](const Span& s){
        return atHigh?Close(s.end,high,tolerance)&&s.start>low+minimum&&high-s.start>=minimum
                     :Close(s.start,low,tolerance)&&s.end<high-minimum&&s.end-low>=minimum;});
    std::optional<LONG> own;
    if(slot!=spans.end()){
        own=atHigh?slot->start:slot->end;
        if(!met||std::any_of(spans.begin(),spans.end(),[&](const Span& s){return Close(atHigh?s.end:s.start,*own,tolerance);}))return own;
    }
    const LONG start=atHigh?low:high;LONG edge=start;
    for(std::size_t step=0;step<spans.size();++step){
        const auto next=std::find_if(spans.begin(),spans.end(),[&](const Span& s){
            return atHigh?Close(s.start,edge,tolerance)&&s.end>edge&&s.end<high-minimum
                         :Close(s.end,edge,tolerance)&&s.start<edge&&s.start>low+minimum;});
        if(next==spans.end())break;
        edge=atHigh?next->end:next->start;
    }
    return edge!=start?std::optional<LONG>(edge):own;
}
// A window sits in the layout when, on each axis, it touches an edge of the
// work area (the far edge may stay free: a half with nothing beside it yet),
// or meets tiles on both sides (the middle of three columns or rows), or
// meets a tile on one side while spanning the whole other axis (the second of
// two columns, with the last one still free).
bool Fits(const RECT& f,const RECT& work,const std::vector<RECT>& tiles,int tolerance){
    const bool l=Close(f.left,work.left,tolerance),r=Close(f.right,work.right,tolerance),
               t=Close(f.top,work.top,tolerance),b=Close(f.bottom,work.bottom,tolerance);
    const bool ml=Meets(f,0,tiles,tolerance),mr=Meets(f,2,tiles,tolerance),
               mt=Meets(f,1,tiles,tolerance),mb=Meets(f,3,tiles,tolerance);
    return (l||r||(ml&&mr)||((ml||mr)&&t&&b))&&
           (t||b||(mt&&mb)||((mt||mb)&&l&&r));
}
bool Sizable(const RECT& frame,const RECT& work){return Width(frame)*8>=Width(work)&&Height(frame)*8>=Height(work);}
}
bool Meets(const RECT& frame,int edge,const std::vector<RECT>& tiles,int tolerance){
    return std::any_of(tiles.begin(),tiles.end(),[&](const RECT& t){
        switch(edge){
        case 0:return Close(t.right,frame.left,tolerance)&&Overlap(t.top,t.bottom,frame.top,frame.bottom)>0;
        case 1:return Close(t.bottom,frame.top,tolerance)&&Overlap(t.left,t.right,frame.left,frame.right)>0;
        case 2:return Close(t.left,frame.right,tolerance)&&Overlap(t.top,t.bottom,frame.top,frame.bottom)>0;
        default:return Close(t.top,frame.bottom,tolerance)&&Overlap(t.left,t.right,frame.left,frame.right)>0;
        }
    });
}
int Tolerance(unsigned dpi){return static_cast<int>((10LL*(dpi?dpi:96)+48)/96);}
bool Docked(const RECT& frame,const RECT& work,int tolerance){
    if(Width(work)<=0||Height(work)<=0||!Sizable(frame,work))return false;
    if(frame.left<work.left-tolerance||frame.top<work.top-tolerance||frame.right>work.right+tolerance||frame.bottom>work.bottom+tolerance)return false;
    const bool l=Close(frame.left,work.left,tolerance),r=Close(frame.right,work.right,tolerance),
               t=Close(frame.top,work.top,tolerance),b=Close(frame.bottom,work.bottom,tolerance);
    if(l&&r&&t&&b)return false; // The whole work area: sized like a maximized window.
    // On a side and at the top or bottom, or on a side and nearly as tall as
    // the work area (an app that sizes itself to "about half" the screen).
    return (l||r)&&(t||b||Height(frame)*4>=Height(work)*3);
}
std::vector<std::size_t> Tiles(const std::vector<RECT>& frames,const std::vector<bool>& arranged,const RECT& work,int tolerance){
    std::vector<bool> tile(frames.size());
    for(std::size_t i=0;i<frames.size();++i)tile[i]=(i<arranged.size()&&arranged[i])||Docked(frames[i],work,tolerance);
    // A window between tiles joins them once it fits among them. Each pass
    // can add the next window inward.
    for(bool added=true;added;){
        added=false;
        std::vector<RECT> known;
        for(std::size_t i=0;i<frames.size();++i)if(tile[i])known.push_back(frames[i]);
        for(std::size_t i=0;i<frames.size();++i){
            if(tile[i]||!Sizable(frames[i],work)||!Fits(frames[i],work,known,tolerance))continue;
            tile[i]=added=true;
        }
    }
    std::vector<std::size_t> result;
    for(std::size_t i=0;i<frames.size();++i)if(tile[i])result.push_back(i);
    return result;
}
Fit Locate(const RECT& frame,const RECT& work,const std::vector<RECT>& tiles,int tolerance){
    Fit fit;
    if(Width(frame)<=0||Height(frame)<=0)return fit;
    const bool l=Close(frame.left,work.left,tolerance),r=Close(frame.right,work.right,tolerance),
               t=Close(frame.top,work.top,tolerance),b=Close(frame.bottom,work.bottom,tolerance);
    if((l&&r)||!Fits(frame,work,tiles,tolerance))return fit; // Full width: neither column.
    return {l?-1:r?1:0,t&&b?0:t?-1:b?1:2,true};
}
std::optional<LONG> Column(const RECT& work,bool right,const std::vector<RECT>& tiles,int tolerance){
    // Columns come from tiles at least a third of the work area's height: a
    // quarter counts, a small window pushed into a corner does not.
    std::vector<Span> spans;
    for(const auto& t:tiles)if(Height(t)*3>=Height(work))spans.push_back({t.left,t.right});
    return Boundary(work.left,work.right,right,spans,Width(work)/8,tolerance,true);
}
RECT Place(const RECT& work,int side,int row,const std::vector<RECT>& tiles,int tolerance,std::uint32_t leftShare,const RECT* column){
    RECT result=Tile(work,side>0,row,leftShare);
    if(column){
        result.left=column->left;result.right=column->right;
        // A side column ends at the work area's edge and on the line it
        // shares with a neighbour, when it is a few pixels off either.
        if(side){
            const auto inner=side>0?&RECT::left:&RECT::right,outer=side>0?&RECT::right:&RECT::left;
            result.*outer=work.*outer;
            for(const auto& t:tiles)if(Close(t.*outer,result.*inner,tolerance)){result.*inner=t.*outer;break;}
        }
    }
    else if(const auto boundary=Column(work,side>0,tiles,tolerance)){
        if(side>0)result.left=*boundary;else result.right=*boundary;
    }
    if(!row)return result;
    // Rows come from the tiles in this column: at least half of the narrower
    // of the two widths is shared.
    std::vector<Span> spans;
    for(const auto& t:tiles){
        const LONG shared=Overlap(t.left,t.right,result.left,result.right);
        if(shared>0&&shared*2>=std::min(Width(t),Width(result)))spans.push_back({t.top,t.bottom});
    }
    if(const auto boundary=Boundary(work.top,work.bottom,row>0,spans,Height(work)/8,tolerance,false)){
        if(row>0)result.top=*boundary;else result.bottom=*boundary;
    }
    return result;
}
Link Linked(const RECT& dragged,const RECT& other,const RECT& work,int tolerance){
    Link link;
    auto touch=[&](LONG a,LONG b){return Close(a,b,tolerance);};
    // Column lines: the dragged frame's left/right edge when it is inside the work area.
    for(const auto source:{&RECT::left,&RECT::right}){
        const LONG x=dragged.*source;
        if(touch(x,work.left)||touch(x,work.right))continue;
        if(touch(other.left,x))link.edge[0]=source;
        if(touch(other.right,x))link.edge[2]=source;
    }
    // Row lines stay inside the dragged frame's column: the window below
    // follows the dragged bottom edge, the window above its top edge.
    if(other.left>=dragged.right-tolerance||other.right<=dragged.left+tolerance)return link;
    auto inside=[&](LONG y){return !touch(y,work.top)&&!touch(y,work.bottom);};
    if(inside(dragged.bottom)&&touch(other.top,dragged.bottom))link.edge[1]=&RECT::bottom;
    if(inside(dragged.top)&&touch(other.bottom,dragged.top))link.edge[3]=&RECT::top;
    return link;
}
RECT Follow(const RECT& other,const Link& link,const RECT& dragged,SIZE minimum){
    RECT r=other;
    if(link.edge[0])r.left=std::min(dragged.*link.edge[0],r.right-minimum.cx);
    if(link.edge[2])r.right=std::max(dragged.*link.edge[2],r.left+minimum.cx);
    if(link.edge[1])r.top=std::min(dragged.*link.edge[1],r.bottom-minimum.cy);
    if(link.edge[3])r.bottom=std::max(dragged.*link.edge[3],r.top+minimum.cy);
    return r;
}
RECT Limit(const RECT& start,const RECT& dragged,const RECT& other,const Link& link,SIZE minimum){
    RECT r=dragged;
    if(link.edge[0])r.*link.edge[0]=std::min(r.*link.edge[0],std::max(other.right-minimum.cx,start.*link.edge[0]));
    if(link.edge[2])r.*link.edge[2]=std::max(r.*link.edge[2],std::min(other.left+minimum.cx,start.*link.edge[2]));
    if(link.edge[1])r.*link.edge[1]=std::min(r.*link.edge[1],std::max(other.bottom-minimum.cy,start.*link.edge[1]));
    if(link.edge[3])r.*link.edge[3]=std::max(r.*link.edge[3],std::min(other.top+minimum.cy,start.*link.edge[3]));
    return r;
}
Motion Classify(const RECT& start,const RECT& now,int tolerance){
    if(EqualRect(&start,&now))return Motion::Still;
    const bool across=Close(now.left,start.left,tolerance)||Close(now.right,start.right,tolerance),
               down=Close(now.top,start.top,tolerance)||Close(now.bottom,start.bottom,tolerance);
    return across&&down?Motion::Edge:Motion::Move;
}
unsigned EdgeBit(LONG RECT::* edge){
    return edge==&RECT::left?LeftEdge:edge==&RECT::top?TopEdge:edge==&RECT::right?RightEdge:edge==&RECT::bottom?BottomEdge:0u;
}
namespace {
void Grow(RECT& into,const RECT& r){
    if(r.right<=r.left||r.bottom<=r.top)return;
    if(into.right>into.left)into={std::min(into.left,r.left),std::min(into.top,r.top),std::max(into.right,r.right),std::max(into.bottom,r.bottom)};
    else into=r;
}
}
void AddBars(Bars& bars,const RECT& dragged,const RECT& other,const Link& link,LONG thickness,unsigned edges){
    const LONG before=thickness/2,after=thickness-before;
    for(int edge=0;edge<4;++edge){
        if(!link.edge[edge]||!(edges&EdgeBit(link.edge[edge])))continue;
        const LONG at=dragged.*link.edge[edge];
        // `edge` is the neighbour's edge that follows: 0 left, 1 top, 2 right, 3 bottom.
        const bool column=edge==0||edge==2;
        const LONG low=column?std::max(dragged.top,other.top):std::max(dragged.left,other.left),
                   high=column?std::min(dragged.bottom,other.bottom):std::min(dragged.right,other.right);
        if(high<=low)continue;
        const int index=column?0:1;
        Grow(bars.line[index],column?RECT{at-before,low,at+after,high}:RECT{low,at-before,high,at+after});
        // The neighbour still sits at its old edge: what lies between it and
        // the bar is the gap.
        const LONG inner=edge<2?at+after:at-before,mine=column?(edge==0?other.left:other.right):(edge==1?other.top:other.bottom);
        const LONG from=edge<2?inner:mine,to=edge<2?mine:inner;
        if(to>from)Grow(bars.gap[index],column?RECT{from,low,to,high}:RECT{low,from,high,to});
    }
}
unsigned EdgesAt(const RECT& frame,POINT point,LONG reach){
    unsigned edges=0;
    const bool across=point.x>=frame.left-reach&&point.x<=frame.right+reach,down=point.y>=frame.top-reach&&point.y<=frame.bottom+reach;
    if(down&&std::abs(point.x-frame.left)<=reach)edges|=LeftEdge;
    if(down&&std::abs(point.x-frame.right)<=reach)edges|=RightEdge;
    if(across&&std::abs(point.y-frame.top)<=reach)edges|=TopEdge;
    if(across&&std::abs(point.y-frame.bottom)<=reach)edges|=BottomEdge;
    return edges;
}
RECT BorderMargin(const RECT& read,LONG limit,bool maximized){
    auto real=[&](LONG v){return v>=0&&v<=limit;};
    LONG border=limit>0?limit-1:0; // Windows' own: one less than the sizing border.
    if(real(read.left)&&(Close(read.left,read.right,1)||Close(read.left,read.bottom,1)))border=read.left;
    else if(real(read.right)&&Close(read.right,read.bottom,1))border=read.right;
    auto side=[&](LONG v){return Close(v,border,1)?v:border;};
    return {side(read.left),Close(read.top,0,1)||(maximized&&Close(read.top,border,1))?read.top:0,side(read.right),side(read.bottom)};
}
RECT Rejoin(const RECT& frame,const std::vector<RECT>& tiles,const std::vector<POINT>& path,LONG reach,int tolerance,const RECT* rest){
    RECT best=frame;LONG nearest=0;
    for(const auto edge:{&RECT::left,&RECT::top,&RECT::right,&RECT::bottom}){
        const bool column=edge==&RECT::left||edge==&RECT::right;
        const auto facing=edge==&RECT::left?&RECT::right:edge==&RECT::right?&RECT::left:edge==&RECT::top?&RECT::bottom:&RECT::top;
        const auto low=column?&RECT::top:&RECT::left,high=column?&RECT::bottom:&RECT::right;
        auto beside=[&](const RECT& t){return Overlap(t.*low,t.*high,frame.*low,frame.*high)*2>=std::min(t.*high-t.*low,frame.*high-frame.*low);};
        // An edge that still meets a tile has not moved.
        if(std::any_of(tiles.begin(),tiles.end(),[&](const RECT& t){return beside(t)&&Close(t.*facing,frame.*edge,tolerance);}))continue;
        for(const auto& t:tiles){
            const LONG line=t.*facing,gap=std::abs(line-frame.*edge);
            RECT back=frame;back.*edge=line;
            if(!beside(t)||Width(back)<=0||Height(back)<=0||(nearest&&gap>=nearest))continue;
            const bool rested=rest&&Close(rest->left,back.left,tolerance)&&Close(rest->top,back.top,tolerance)&&Close(rest->right,back.right,tolerance)&&Close(rest->bottom,back.bottom,tolerance);
            if(!rested&&!std::any_of(path.begin(),path.end(),[&](const POINT& p){const LONG across=column?p.x:p.y,along=column?p.y:p.x;
                return std::abs(across-line)<=reach&&along>=std::max(t.*low,frame.*low)&&along<std::min(t.*high,frame.*high);}))continue;
            best=back;nearest=gap;
        }
    }
    return best;
}
bool Sheared(const RECT& start,const RECT& now,unsigned edges,int tolerance){
    const bool rows=(edges&(TopEdge|BottomEdge))!=0,columns=(edges&(LeftEdge|RightEdge))!=0;
    if(rows==columns)return false;
    return rows?Close(now.left,start.left,tolerance)&&Close(now.right,start.right,tolerance)&&!Close(Height(now),Height(start),tolerance)
               :Close(now.top,start.top,tolerance)&&Close(now.bottom,start.bottom,tolerance)&&!Close(Width(now),Width(start),tolerance);
}
RECT Project(const RECT& start,const RECT& now,unsigned edges){
    RECT r=start;
    for(const auto edge:{&RECT::left,&RECT::top,&RECT::right,&RECT::bottom})if(edges&EdgeBit(edge))r.*edge=now.*edge;
    return r;
}
POINT PressPoint(const std::vector<Step>& trail,DWORD when,SIZE slack){
    if(trail.empty())return {};
    POINT best=trail[0].at;DWORD rest=when-trail[0].time;
    for(size_t i=1;i<trail.size();++i){
        const POINT at=trail[i].at;
        if(!std::all_of(trail.begin()+1,trail.begin()+static_cast<std::ptrdiff_t>(i),[&](const Step& s){return std::abs(s.at.x-at.x)<=slack.cx&&std::abs(s.at.y-at.y)<=slack.cy;}))break;
        const DWORD stayed=trail[i-1].time-trail[i].time;
        if(stayed>rest){rest=stayed;best=at;}
    }
    return best;
}
bool GrabsRowLine(const RECT& frame,POINT point,const std::vector<RECT>& others,LONG reach,int tolerance){
    if(point.x<frame.left||point.x>=frame.right||point.y<frame.top||point.y>frame.top+reach)return false;
    return std::any_of(others.begin(),others.end(),[&](const RECT& o){
        return Close(o.bottom,frame.top,tolerance)&&point.x>=o.left&&point.x<o.right;});
}
std::optional<std::uint32_t> SharedSplit(const RECT& left,const RECT& right,const RECT& work){
    const auto width=static_cast<std::int64_t>(work.right)-work.left;
    if(width<=1||work.bottom<=work.top||left.left!=work.left||right.right!=work.right||
       left.top!=work.top||right.top!=work.top||left.bottom!=work.bottom||right.bottom!=work.bottom||
       left.right!=right.left||left.right<=work.left||left.right>=work.right)return {};
    auto share=static_cast<std::uint32_t>(((static_cast<std::int64_t>(left.right)-work.left)*10000+width-1)/width);
    return Valid(share)?std::optional<std::uint32_t>(share):std::nullopt;
}
std::wstring DisplayIdentity(HMONITOR monitor){
    MONITORINFOEXW info{};info.cbSize=sizeof(info);
    if(!monitor||!GetMonitorInfoW(monitor,&info))return {};
    auto interfaceName=[&]()->std::wstring{
        DISPLAY_DEVICEW device{};device.cb=sizeof(device);
        if(EnumDisplayDevicesW(info.szDevice,0,&device,EDD_GET_DEVICE_INTERFACE_NAME)&&device.DeviceID[0])return device.DeviceID;
        return {};
    };
    for(int attempt=0;attempt<3;++attempt){
        UINT32 pathCount{},modeCount{};
        if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&pathCount,&modeCount)!=ERROR_SUCCESS)return interfaceName();
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        LONG status=QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&pathCount,paths.data(),&modeCount,modes.data(),nullptr);
        if(status==ERROR_INSUFFICIENT_BUFFER)continue;
        if(status!=ERROR_SUCCESS)return interfaceName();
        std::wstring identity;
        for(UINT32 i=0;i<pathCount;++i){
            const auto& path=paths[i];
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
            source.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(source),path.sourceInfo.adapterId,path.sourceInfo.id};
            if(DisplayConfigGetDeviceInfo(&source.header)!=ERROR_SUCCESS||_wcsicmp(source.viewGdiDeviceName,info.szDevice))continue;
            DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
            target.header={DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,sizeof(target),path.targetInfo.adapterId,path.targetInfo.id};
            if(DisplayConfigGetDeviceInfo(&target.header)!=ERROR_SUCCESS||!target.monitorDevicePath[0])return {};
            if(!identity.empty()&&_wcsicmp(identity.c_str(),target.monitorDevicePath))return {};
            identity=target.monitorDevicePath;
        }
        return identity.empty()?interfaceName():identity;
    }
    return {};
}
std::uint32_t Preferences::Load(const std::wstring& display) const{
    if(display.empty())return DefaultShare;
    Record record{};DWORD bytes=sizeof(record);
    if(RegGetValueW(HKEY_CURRENT_USER,key_.c_str(),display.c_str(),RRF_RT_REG_BINARY,nullptr,&record,&bytes)!=ERROR_SUCCESS||
       bytes!=sizeof(record)||record.size!=sizeof(record)||record.version!=1||record.reserved||!Valid(record.share))return DefaultShare;
    return record.share;
}
bool Preferences::Save(const std::wstring& display,std::uint32_t leftShare) const{
    if(display.empty()||!Valid(leftShare))return false;
    Record before{};DWORD bytes=sizeof(before);
    LONG status=RegGetValueW(HKEY_CURRENT_USER,key_.c_str(),display.c_str(),RRF_RT_REG_BINARY,nullptr,&before,&bytes);
    if(status==ERROR_MORE_DATA)return false;
    if(status==ERROR_SUCCESS&&before.version>1)return false;
    HKEY key{};
    if(RegCreateKeyExW(HKEY_CURRENT_USER,key_.c_str(),0,nullptr,0,KEY_SET_VALUE,nullptr,&key,nullptr)!=ERROR_SUCCESS)return false;
    Record record;record.share=leftShare;
    status=RegSetValueExW(key,display.c_str(),0,REG_BINARY,reinterpret_cast<const BYTE*>(&record),sizeof(record));
    RegCloseKey(key);return status==ERROR_SUCCESS;
}
}
