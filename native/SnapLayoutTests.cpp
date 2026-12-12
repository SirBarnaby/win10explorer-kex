#include "SnapLayout.h"
#include <fstream>
#include <iostream>
#include <string>
#include <cstdint>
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
    // The layout: tiles read from the other windows on the work area.
    RECT screen{0,0,1000,800};
    const int tol=snap::Tolerance(96);
    check("tolerance_scales_with_dpi",tol==10&&snap::Tolerance(144)==15&&snap::Tolerance(0)==10);
    auto place=[&](int side,int row,const std::vector<RECT>& tiles,std::uint32_t share=snap::DefaultShare){return snap::Place(screen,side,row,tiles,tol,share);};
    // A window that opened on the left 40%, never snapped by Windows.
    const std::vector<RECT> opened{RECT{0,0,400,800}};
    check("right_fills_beside_unsnapped_left_window",same(place(1,0,opened),RECT{400,0,1000,800}));
    check("top_right_fills_beside_unsnapped_left_window",same(place(1,-1,opened),RECT{400,0,1000,400}));
    check("unsnapped_window_a_few_pixels_off_still_counts",same(place(1,0,{RECT{6,4,630,795}}),RECT{630,0,1000,800}));
    check("left_takes_the_slot_of_the_left_window",same(place(-1,0,opened),RECT{0,0,400,800}));
    check("tall_window_on_the_left_counts",snap::Docked(RECT{0,40,480,760},screen,tol)&&same(place(1,0,{RECT{0,40,480,760}}),RECT{480,0,1000,800}));
    check("tiles_win_over_saved_share",same(place(1,0,opened,3000),RECT{400,0,1000,800}));
    check("empty_layout_uses_saved_share",same(place(1,0,{},3000),snap::Tile(screen,true,0,3000)));
    check("resized_left_window_sets_column",same(place(1,0,{RECT{0,0,600,800}}),RECT{600,0,1000,800}));
    check("same_column_keeps_resized_width",same(place(-1,1,{RECT{0,0,600,800}}),RECT{0,400,600,800}));
    // Right-hand tiles decide the column the same way.
    check("left_fills_beside_right_window",same(place(-1,0,{RECT{700,0,1000,800}}),RECT{0,0,700,800}));
    check("bottom_right_fills_under_resized_cell",same(place(1,1,{RECT{700,0,1000,300}}),RECT{700,300,1000,800}));
    check("left_column_rows_stay_in_middle",same(place(-1,-1,{RECT{700,0,1000,300}}),RECT{0,0,700,400}));
    check("topmost_tile_wins",same(place(1,0,{RECT{0,0,550,800},RECT{0,0,450,800}}),RECT{550,0,1000,800}));
    check("corner_tiles_make_a_column",same(place(1,0,{RECT{0,0,450,400},RECT{0,400,450,800}}),RECT{450,0,1000,800}));
    check("small_corner_window_does_not_make_a_column",same(place(1,0,{RECT{0,0,300,200}}),snap::Tile(screen,true,0)));
    // Three columns: the free space beside the run of tiles, else the end slot.
    const std::vector<RECT> two{RECT{0,0,333,800},RECT{333,0,666,800}};
    check("right_fills_after_two_columns",same(place(1,0,two),RECT{666,0,1000,800}));
    const std::vector<RECT> three{RECT{0,0,333,800},RECT{333,0,666,800},RECT{666,0,1000,800}};
    check("right_takes_last_of_three_columns",same(place(1,0,three),RECT{666,0,1000,800}));
    check("left_takes_first_of_three_columns",same(place(-1,0,three),RECT{0,0,333,800}));
    check("left_fills_before_two_right_columns",same(place(-1,0,{RECT{333,0,666,800},RECT{666,0,1000,800}}),RECT{0,0,333,800}));
    // A window left on the near side with a gap beside it does not set the
    // column: the snap fills up to the window on the other side.
    const std::vector<RECT> gap{RECT{0,0,333,800},RECT{666,0,1000,800}};
    check("left_fills_to_right_window_over_a_gap",same(place(-1,0,gap),RECT{0,0,666,800}));
    check("right_fills_to_left_window_over_a_gap",same(place(1,0,gap),RECT{333,0,1000,800}));
    check("left_stops_at_right_window_under_a_wider_one",same(place(-1,0,{RECT{0,0,700,800},RECT{600,0,1000,800}}),RECT{0,0,600,800}));
    check("left_keeps_a_column_its_neighbour_meets",same(place(-1,0,{RECT{0,0,333,800},RECT{333,0,500,800},RECT{666,0,1000,800}}),RECT{0,0,333,800}));
    // The owner's desk, 12 Dec 2026: a floating Java window just inside the
    // top left corner ended near the left third.
    const RECT desk{66,0,1920,1080};
    const std::vector<RECT> javaAndRightThird{RECT{73,0,659,393},RECT{1302,0,1920,1080}};
    check("left_fills_past_a_floating_corner_window",snap::Tiles(javaAndRightThird,{false,true},desk,tol).size()==2&&
        same(snap::Place(desk,-1,0,javaAndRightThird,tol,4828),RECT{66,0,1302,1080}));
    // Up and Down stay in the window's own column beside such a gap.
    const RECT filled{0,0,666,800},cell{0,0,333,400};
    check("up_keeps_a_filled_column",same(snap::Place(screen,-1,-1,gap,tol,snap::DefaultShare,&filled),RECT{0,0,666,400}));
    check("down_keeps_the_column_of_the_cell_below",same(snap::Place(screen,-1,1,{RECT{0,400,333,800},RECT{666,0,1000,800}},tol,snap::DefaultShare,&cell),RECT{0,400,333,800}));
    const RECT middleColumn{333,0,666,800};
    check("middle_column_splits_in_place",same(snap::Place(screen,0,-1,{three[0],three[2]},tol,snap::DefaultShare,&middleColumn),RECT{333,0,666,400}));
    // Three rows in the right column.
    const std::vector<RECT> rows{RECT{500,0,1000,266},RECT{500,266,1000,533}};
    check("down_fills_under_two_rows",same(place(1,1,rows),RECT{500,533,1000,800}));
    check("up_takes_the_top_row",same(place(1,-1,rows),RECT{500,0,1000,266}));
    check("down_takes_the_bottom_row",same(place(1,1,{RECT{500,0,1000,266},RECT{500,533,1000,800}}),RECT{500,533,1000,800}));
    check("rows_of_other_column_are_ignored",same(place(-1,1,{RECT{500,0,1000,266},RECT{0,0,500,800}}),RECT{0,400,500,800}));
    // Which windows are tiles.
    check("docked_shapes",snap::Docked(RECT{0,0,400,800},screen,tol)&&snap::Docked(RECT{600,400,1000,800},screen,tol)&&
        snap::Docked(RECT{0,0,1000,300},screen,tol)&&!snap::Docked(RECT{300,0,700,800},screen,tol));
    check("floating_shapes_are_not_docked",!snap::Docked(RECT{100,100,600,700},screen,tol)&&!snap::Docked(RECT{0,200,400,600},screen,tol)&&
        !snap::Docked(screen,screen,tol)&&!snap::Docked(RECT{0,0,90,800},screen,tol));
    const auto found=snap::Tiles({RECT{0,0,333,800},RECT{333,100,666,700},RECT{333,0,666,800},RECT{666,0,1000,800},RECT{100,100,500,500}},{},screen,tol);
    check("tiles_include_docked_and_fitted_windows",found==std::vector<std::size_t>({0,2,3}));
    const auto middle=snap::Tiles({RECT{0,0,500,300},RECT{0,300,500,550},RECT{0,550,500,800}},{},screen,tol);
    check("middle_row_between_tiles_is_a_tile",middle.size()==3);
    // Two columns with the last third free: the second column is a tile, so
    // a snap to the right fills only the free third.
    const auto twoColumns=snap::Tiles({RECT{0,0,333,800},RECT{333,0,666,800}},{},screen,tol);
    check("second_of_two_columns_is_a_tile",twoColumns.size()==2);
    check("right_fills_after_two_tiled_columns",same(place(1,0,{RECT{0,0,333,800},RECT{333,0,666,800}}),RECT{666,0,1000,800}));
    check("short_window_beside_a_column_is_not_a_tile",snap::Tiles({RECT{0,0,333,800},RECT{333,100,666,700}},{},screen,tol).size()==1);
    check("arranged_window_is_a_tile",snap::Tiles({RECT{100,100,600,700}},{true},screen,tol).size()==1);
    // Where a window sits.
    auto fit=[&](const RECT& f,const std::vector<RECT>& tiles){return snap::Locate(f,screen,tiles,tol);};
    auto is=[](snap::Fit f,int side,int row,bool cell){return f.side==side&&f.row==row&&f.cell==cell;};
    check("locate_half_and_cells",is(fit(RECT{0,0,640,800},{}),-1,0,true)&&is(fit(RECT{640,0,1000,330},{}),1,-1,true)&&is(fit(RECT{0,330,640,800},{}),-1,1,true));
    check("locate_floating",is(fit(RECT{100,100,600,700},{}),0,0,false)&&is(fit(RECT{0,330,640,700},{}),0,0,false)&&is(fit(screen,{}),0,0,false));
    check("locate_middle_row",is(fit(RECT{0,300,500,550},{RECT{0,0,500,300},RECT{0,550,500,800}}),-1,2,true));
    check("locate_middle_column",is(fit(middleColumn,{three[0],three[2]}),0,0,true)&&is(fit(RECT{333,0,666,400},{three[0],three[2]}),0,-1,true));
    check("locate_lone_middle_window_is_floating",is(fit(middleColumn,{}),0,0,false));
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
    // Bars: 16 px centred on the dragged edge, and the darkened gap the
    // dragged window leaves before its neighbour follows.
    snap::Bars rowBars;snap::AddBars(rowBars,RECT{600,300,1000,800},topRight,snap::Linked(bottomRight,topRight,screen),16,snap::TopEdge);
    check("row_bar_is_centred_on_dragged_top",same(rowBars.line[1],RECT{600,292,1000,308})&&IsRectEmpty(&rowBars.line[0])&&IsRectEmpty(&rowBars.gap[1]));
    snap::Bars shrink;snap::AddBars(shrink,RECT{600,550,1000,800},topRight,snap::Linked(bottomRight,topRight,screen),16,snap::TopEdge);
    check("row_gap_lies_between_neighbour_and_bar",same(shrink.line[1],RECT{600,542,1000,558})&&same(shrink.gap[1],RECT{600,400,1000,542}));
    snap::Bars columnBars;snap::AddBars(columnBars,RECT{0,0,700,800},topRight,snap::Linked(leftHalf,topRight,screen),16,snap::RightEdge);
    snap::AddBars(columnBars,RECT{0,0,700,800},bottomRight,snap::Linked(leftHalf,bottomRight,screen),16,snap::RightEdge);
    check("column_bar_spans_both_corners",same(columnBars.line[0],RECT{692,0,708,800})&&IsRectEmpty(&columnBars.line[1]));
    snap::Bars oneLine;snap::AddBars(oneLine,RECT{600,250,1000,800},topRight,snap::Linked(bottomRight,topRight,screen),16,snap::TopEdge);
    check("only_grabbed_edges_get_bars",!IsRectEmpty(&oneLine.line[1])&&IsRectEmpty(&oneLine.line[0]));
    check("edges_at_pointer",snap::EdgesAt(bottomRight,POINT{800,403},8)==snap::TopEdge&&snap::EdgesAt(bottomRight,POINT{597,402},8)==(snap::TopEdge|snap::LeftEdge)&&
        snap::EdgesAt(bottomRight,POINT{800,600},8)==0&&snap::EdgesAt(bottomRight,POINT{800,380},8)==0);
    check("left_fills_up_to_right_third_whatever_the_remembered_split",same(snap::Place(RECT{0,0,1920,1040},-1,0,{RECT{1280,0,1920,1040}},3,3333,nullptr),RECT{0,0,1280,1040})&&
        same(snap::Place(RECT{0,0,1920,1040},-1,0,{RECT{1280,0,1920,1040}},3,6667,nullptr),RECT{0,0,1280,1040}));
    // The invisible border, read at rest and while the window moves.
    check("border_at_rest_is_kept",same(snap::BorderMargin(RECT{7,0,7,7},8),RECT{7,0,7,7})&&same(snap::BorderMargin(RECT{0,0,0,0},8),RECT{0,0,0,0})&&same(snap::BorderMargin(RECT{8,1,8,7},8),RECT{8,1,8,7}));
    check("border_ignores_lagging_bottom",same(snap::BorderMargin(RECT{7,0,7,-5},8),RECT{7,0,7,7})&&same(snap::BorderMargin(RECT{7,0,7,257},8),RECT{7,0,7,7}));
    check("border_ignores_lagging_top",same(snap::BorderMargin(RECT{7,250,7,7},8),RECT{7,0,7,7})&&same(snap::BorderMargin(RECT{7,-12,7,7},8),RECT{7,0,7,7}));
    check("border_tells_lagging_top_from_maximized",same(snap::BorderMargin(RECT{7,6,7,7},8),RECT{7,0,7,7})&&same(snap::BorderMargin(RECT{8,8,8,8},8,true),RECT{8,8,8,8}));
    check("border_ignores_lagging_column_edge",same(snap::BorderMargin(RECT{19,0,7,7},8),RECT{7,0,7,7})&&same(snap::BorderMargin(RECT{7,0,-30,7},8),RECT{7,0,7,7}));
    check("border_falls_back_when_all_lag",same(snap::BorderMargin(RECT{60,30,-46,90},8),RECT{7,0,7,7}));
    // A drag read late: the edge goes back to the line the pointer pressed.
    const std::vector<POINT> pressed{{800,300},{800,360},{800,401}};
    check("late_bottom_edge_rejoins_line",same(snap::Rejoin(RECT{600,0,1000,300},{leftHalf,bottomRight},pressed,8,10),topRight));
    check("late_top_edge_rejoins_line",same(snap::Rejoin(RECT{600,300,1000,800},{leftHalf,topRight},pressed,8,10),bottomRight));
    check("edge_on_its_line_stays",same(snap::Rejoin(RECT{600,0,1000,396},{leftHalf,bottomRight},pressed,8,10),RECT{600,0,1000,396}));
    check("edge_pressed_elsewhere_stays",same(snap::Rejoin(RECT{600,0,1000,300},{leftHalf,bottomRight},{{800,300}},8,10),RECT{600,0,1000,300})&&
        same(snap::Rejoin(RECT{600,0,1000,300},{leftHalf,bottomRight},{{300,401}},8,10),RECT{600,0,1000,300}));
    check("late_edge_rejoins_where_the_window_rested",same(snap::Rejoin(RECT{600,0,1000,300},{leftHalf,bottomRight},{},8,10,&topRight),topRight)&&
        same(snap::Rejoin(RECT{600,0,1000,300},{leftHalf,bottomRight},{},8,10),RECT{600,0,1000,300}));
    const RECT restedElsewhere{600,0,1000,500},movedSideways{560,0,960,300};
    check("another_rest_place_rejoins_nothing",same(snap::Rejoin(RECT{600,0,1000,300},{leftHalf,bottomRight},{},8,10,&restedElsewhere),RECT{600,0,1000,300})&&
        same(snap::Rejoin(movedSideways,{bottomRight},{},8,10,&topRight),movedSideways));
    check("late_column_edge_rejoins_line",same(snap::Rejoin(RECT{0,0,480,800},{topRight,bottomRight},{{480,200},{598,200}},8,10),leftHalf));
    // The opposite edge never takes part in an edge drag.
    check("jumped_opposite_edge_is_a_resize",snap::Sheared(topRight,RECT{600,250,1000,480},snap::BottomEdge)&&!snap::Sheared(topRight,RECT{600,80,1000,480},snap::BottomEdge)&&
        !snap::Sheared(topRight,RECT{640,250,960,480},snap::BottomEdge)&&!snap::Sheared(topRight,RECT{600,250,1000,480},0));
    check("only_grabbed_edges_are_taken",same(snap::Project(topRight,RECT{600,250,1000,480},snap::BottomEdge),RECT{600,0,1000,480})&&
        same(snap::Project(bottomRight,RECT{600,300,1000,700},snap::TopEdge),RECT{600,300,1000,800}));
    // Newest first: the report comes after the pointer left the drag rectangle.
    auto pressAt=[](const std::vector<snap::Step>& trail){return snap::PressPoint(trail,1000,SIZE{4,4});};
    auto at=[](POINT p,long x,long y){return p.x==x&&p.y==y;};
    check("press_is_where_the_pointer_rested",at(pressAt({{{800,424},1000},{{800,408},700},{{800,350},690}}),800,408)&&
        at(pressAt({{{800,413},1000},{{800,412},992},{{800,410},984},{{800,408},300},{{790,380},290}}),800,408));
    check("press_reported_at_once_is_the_pointer",at(pressAt({{{800,405},600},{{800,401},590},{{800,390},580}}),800,405));
    check("rest_outside_the_drag_rectangle_is_no_press",at(pressAt({{{800,420},1000},{{800,414},995},{{800,405},100}}),800,414)&&at(pressAt({}),0,0));
    check("caption_under_row_line_grabs_it",snap::GrabsRowLine(bottomRight,POINT{800,405},{topRight},8,3)&&
        !snap::GrabsRowLine(bottomRight,POINT{800,420},{topRight},8,3)&&!snap::GrabsRowLine(bottomRight,POINT{800,405},{},8,3)&&
        !snap::GrabsRowLine(bottomRight,POINT{800,395},{topRight},8,3));
    check("motion_still_edge_move",snap::Classify(topRight,topRight)==snap::Motion::Still&&
        snap::Classify(bottomRight,RECT{600,120,1000,800})==snap::Motion::Edge&&snap::Classify(bottomRight,RECT{580,400,980,780})==snap::Motion::Move);
    check("motion_one_pixel_nudge_is_still_an_edge_drag",snap::Classify(bottomRight,RECT{601,90,1000,799})==snap::Motion::Edge);
    check("motion_corner_drag_is_an_edge_drag",snap::Classify(bottomRight,RECT{500,300,1000,800})==snap::Motion::Edge);
    check("work_area_edges_never_link",!snap::Linked(RECT{0,0,1000,800},leftHalf,screen).Any());
    check("unrelated_window_does_not_follow",!snap::Linked(leftHalf,RECT{650,100,950,700},screen).Any());
    check("minimum_size_stops_follower",same(snap::Follow(RECT{600,0,1000,800},pair,RECT{0,0,950,800},SIZE{200,100}),RECT{800,0,1000,800}));
    check("minimum_height_stops_dragged_row_edge",same(snap::Limit(topRight,RECT{600,0,1000,780},bottomRight,stack,SIZE{100,150}),RECT{600,0,1000,650})&&same(snap::Limit(topRight,RECT{600,0,1000,300},bottomRight,stack,SIZE{100,150}),RECT{600,0,1000,300}));
    check("minimum_width_stops_dragged_column_edge",same(snap::Limit(RECT{0,0,600,800},RECT{0,0,950,800},RECT{600,0,1000,800},pair,SIZE{200,100}),RECT{0,0,800,800}));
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
