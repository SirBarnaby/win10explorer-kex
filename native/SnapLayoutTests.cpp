#include "SnapLayout.h"
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

int wmain(int argc,wchar_t** argv){
    if(argc!=2)return 2;
    std::vector<std::pair<std::string,bool>> checks;
    auto check=[&](const char* name,bool pass){checks.emplace_back(name,pass);};
    auto same=[](const RECT& a,const RECT& b){return EqualRect(&a,&b)!=FALSE;};
    RECT work{-1921,-50,0,1031};
    RECT left=snap::Tile(work,false,0,4000),right=snap::Tile(work,true,0,4000);
    check("forty_percent_uses_current_work_area",same(left,RECT{-1921,-50,-1153,1031}));
    check("complementary_odd_width_has_no_gap",left.right==right.left&&right.right==work.right&&right.top==work.top&&right.bottom==work.bottom);
    check("bottom_corner_keeps_horizontal_preference",same(snap::Tile(work,false,1,4000),RECT{-1921,490,-1153,1031}));
    check("top_right_keeps_complementary_width",same(snap::Tile(work,true,-1,4000),RECT{-1153,-50,0,490}));
    check("default_half_uses_one_boundary",same(snap::Tile(work,false,0),RECT{-1921,-50,-961,1031}));
    check("sixty_percent_complements_forty",same(snap::Tile(RECT{0,0,1000,800},true,0,6000),RECT{600,0,1000,800}));
    check("changed_work_area_recomputes_split",same(snap::Tile(RECT{20,40,1220,940},false,0,4000),RECT{20,40,500,940}));
    check("invalid_share_uses_default",same(snap::Tile(work,false,0,0),snap::Tile(work,false,0))&&same(snap::Tile(work,true,0,10000),snap::Tile(work,true,0)));
    auto observed=snap::SharedSplit(RECT{0,0,400,800},RECT{400,0,1000,800},RECT{0,0,1000,800});
    check("completed_pair_measures_forty_percent",observed&&*observed==4000);
    check("unrelated_geometry_does_not_measure",!snap::SharedSplit(RECT{20,0,400,800},RECT{400,0,1000,800},RECT{0,0,1000,800}));
    check("overlapping_pair_does_not_measure",!snap::SharedSplit(RECT{0,0,500,800},RECT{400,0,1000,800},RECT{0,0,1000,800}));
    check("corner_pair_does_not_measure",!snap::SharedSplit(RECT{0,0,400,400},RECT{400,0,1000,800},RECT{0,0,1000,800}));
    check("zero_width_work_does_not_measure",!snap::SharedSplit(RECT{},RECT{},RECT{}));
    auto odd=snap::SharedSplit(left,right,work);
    check("odd_width_measurement_round_trips_pixels",odd&&same(snap::Tile(work,false,0,*odd),left));
    // Live grid: one snapped window whose inner edge was dragged.
    RECT screen{0,0,1000,800};
    snap::Grid wide;wide.Observe(RECT{0,0,600,800},screen);
    check("resized_left_window_sets_column",wide.column&&*wide.column==600);
    check("right_half_fills_beside_resized_left",same(snap::Tile(screen,true,0,wide),RECT{600,0,1000,800}));
    check("top_right_fills_beside_resized_left",same(snap::Tile(screen,true,-1,wide),RECT{600,0,1000,400}));
    check("same_column_keeps_resized_width",same(snap::Tile(screen,false,1,wide),RECT{0,400,600,800}));
    check("grid_wins_over_saved_share",same(snap::Tile(screen,true,0,wide,3000),RECT{600,0,1000,800}));
    snap::Grid empty;
    check("empty_grid_uses_saved_share",same(snap::Tile(screen,true,0,empty,3000),snap::Tile(screen,true,0,3000)));
    snap::Grid cells;cells.Observe(RECT{700,0,1000,300},screen);
    check("right_top_cell_sets_column_and_row",cells.column&&*cells.column==700&&cells.row[1]&&*cells.row[1]==300&&!cells.row[0]);
    check("bottom_right_fills_under_resized_cell",same(snap::Tile(screen,true,1,cells),RECT{700,300,1000,800}));
    check("left_column_rows_stay_in_middle",same(snap::Tile(screen,false,-1,cells),RECT{0,0,700,400}));
    snap::Grid first;first.Observe(RECT{0,0,550,800},screen);first.Observe(RECT{450,0,1000,800},screen);
    check("topmost_snapped_window_wins",first.column&&*first.column==550);
    snap::Grid floating;floating.Observe(RECT{0,200,400,500},screen);floating.Observe(RECT{100,100,600,700},screen);floating.Observe(screen,screen);
    check("floating_and_full_windows_are_ignored",!floating.column&&!floating.row[0]&&!floating.row[1]);
    check("classify_resized_cells",snap::Classify(RECT{0,0,640,800},screen).side==-1&&snap::Classify(RECT{0,0,640,800},screen).row==0&&
        snap::Classify(RECT{640,0,1000,330},screen).side==1&&snap::Classify(RECT{640,0,1000,330},screen).row==-1&&
        snap::Classify(RECT{0,330,640,800},screen).row==1&&snap::Classify(RECT{0,330,640,700},screen).side==0);
    // Divider drags.
    const SIZE minSize{100,100};
    RECT leftHalf{0,0,600,800},topRight{600,0,1000,400},bottomRight{600,400,1000,800};
    auto pair=snap::Linked(leftHalf,RECT{600,0,1000,800},screen);
    check("column_bar_links_side_by_side_pair",pair.edge[0]==&RECT::right&&!pair.edge[1]&&!pair.edge[2]&&!pair.edge[3]);
    check("column_bar_moves_partner",same(snap::Follow(RECT{600,0,1000,800},pair,RECT{0,0,700,800},minSize),RECT{700,0,1000,800}));
    check("column_bar_moves_both_corners",snap::Linked(leftHalf,topRight,screen).edge[0]==&RECT::right&&snap::Linked(leftHalf,bottomRight,screen).edge[0]==&RECT::right);
    auto stack=snap::Linked(topRight,bottomRight,screen);
    check("row_bar_links_stacked_pair",stack.edge[1]==&RECT::bottom&&stack.edge[0]==&RECT::left&&!stack.edge[2]&&!stack.edge[3]);
    check("row_bar_moves_bottom_window",same(snap::Follow(bottomRight,stack,RECT{600,0,1000,250},minSize),RECT{600,250,1000,800}));
    check("dragging_bottom_window_top_moves_top_window",same(snap::Follow(topRight,snap::Linked(bottomRight,topRight,screen),RECT{600,520,1000,800},minSize),RECT{600,0,1000,520}));
    const auto across=snap::Linked(topRight,RECT{0,400,600,800},screen);
    check("row_bar_ignores_other_column",!across.edge[1]&&!across.edge[3]&&across.edge[2]==&RECT::left);
    RECT topLeft{0,0,600,400},bottomLeft{0,400,600,800};
    auto grid=snap::Linked(topLeft,bottomLeft,screen);
    check("column_bar_keeps_column_straight",grid.edge[2]==&RECT::right&&grid.edge[1]==&RECT::bottom);
    check("work_area_edges_never_link",!snap::Linked(RECT{0,0,1000,800},leftHalf,screen).Any());
    check("unrelated_window_does_not_follow",!snap::Linked(leftHalf,RECT{650,100,950,700},screen).Any());
    check("minimum_size_stops_follower",same(snap::Follow(RECT{600,0,1000,800},pair,RECT{0,0,950,800},SIZE{200,100}),RECT{800,0,1000,800}));
    check("minimum_height_stops_follower",same(snap::Follow(bottomRight,stack,RECT{600,0,1000,780},SIZE{100,150}),RECT{600,650,1000,800}));
    std::wstring key=L"Software\\Win10NativePatch\\Tests\\Split-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    snap::Preferences preferences(key);
    check("missing_display_defaults_to_half",preferences.Load(L"display-a")==5000);
    bool saved=preferences.Save(L"display-a",4000);
    check("intentional_split_can_be_saved",saved);
    snap::Preferences restarted(key);
    check("new_store_instance_remembers_split",restarted.Load(L"display-a")==4000);
    check("other_display_keeps_its_default",restarted.Load(L"display-b")==5000);
    check("display_preferences_are_independent",preferences.Save(L"display-b",6000)&&restarted.Load(L"display-a")==4000&&restarted.Load(L"display-b")==6000);
    check("invalid_share_cannot_replace_preference",!preferences.Save(L"display-a",0)&&!preferences.Save(L"display-a",10000)&&preferences.Load(L"display-a")==4000);
    check("unknown_display_is_not_persisted",!preferences.Save(L"",4000)&&preferences.Load(L"")==5000);
    HKEY raw{};
    if(RegOpenKeyExW(HKEY_CURRENT_USER,key.c_str(),0,KEY_SET_VALUE,&raw)==ERROR_SUCCESS){
        DWORD corrupt=123;
        RegSetValueExW(raw,L"display-a",0,REG_DWORD,reinterpret_cast<const BYTE*>(&corrupt),sizeof(corrupt));
        check("corrupt_record_uses_default",preferences.Load(L"display-a")==5000);
        struct Record{DWORD size,version,share,reserved;} future{16,2,4000,0};
        RegSetValueExW(raw,L"display-a",0,REG_BINARY,reinterpret_cast<const BYTE*>(&future),sizeof(future));
        check("future_record_is_not_interpreted",preferences.Load(L"display-a")==5000);
        check("future_record_is_preserved",!preferences.Save(L"display-a",6000));
        RegCloseKey(raw);
    }else{
        check("corrupt_record_uses_default",false);check("future_record_is_not_interpreted",false);check("future_record_is_preserved",false);
    }
    RegDeleteTreeW(HKEY_CURRENT_USER,key.c_str());
    bool success=true;for(const auto& c:checks)success=success&&c.second;
    std::ofstream out(argv[1]);
    out<<"{\"success\":"<<(success?"true":"false")<<",\"checks\":[";
    for(size_t i=0;i<checks.size();++i)out<<(i?",":"")<<"{\"name\":\""<<checks[i].first<<"\",\"passed\":"<<(checks[i].second?"true":"false")<<"}";
    out<<"]}\n";return !out?2:success?0:1;
}
