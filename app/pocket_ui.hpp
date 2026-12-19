#pragma once

#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace pocket {
inline const ImVec4 bg{.08f,.11f,.09f,1}, panel{.15f,.20f,.15f,1}, edge{.31f,.39f,.29f,1};
inline const ImVec4 light{.94f,.95f,.89f,1}, muted{.72f,.78f,.67f,1}, moss{.85f,.91f,.64f,1}, ink{.11f,.16f,.10f,1};
inline ImU32 color(ImVec4 c) { return ImGui::GetColorU32(c); }
inline void style() {
    auto& s=ImGui::GetStyle();
    s.WindowPadding={18,12};
    s.ItemSpacing={8,7};
    s.FramePadding={10,6};
    s.CellPadding={10,4};
    s.WindowRounding=12; s.FrameRounding=8; s.PopupRounding=10;
    s.TabRounding=8; s.GrabRounding=7; s.ScrollbarRounding=8;
    auto* c=s.Colors;
    c[ImGuiCol_Text]=light;
    c[ImGuiCol_TextDisabled]=muted;
    c[ImGuiCol_WindowBg]=bg;
    c[ImGuiCol_ChildBg]=panel;
    c[ImGuiCol_PopupBg]={.12f,.16f,.13f,1};
    c[ImGuiCol_MenuBarBg]={.13f,.18f,.14f,1};
    c[ImGuiCol_FrameBg]=panel;
    c[ImGuiCol_FrameBgHovered]={.23f,.31f,.22f,1};
    c[ImGuiCol_FrameBgActive]=edge;
    c[ImGuiCol_Border]=edge;
    c[ImGuiCol_Separator]=edge;
    c[ImGuiCol_Button]={.20f,.265f,.195f,1};
    c[ImGuiCol_ButtonHovered]={.23f,.31f,.22f,1};
    c[ImGuiCol_ButtonActive]=edge;
    c[ImGuiCol_Header]=panel;
    c[ImGuiCol_HeaderHovered]={.25f,.34f,.23f,1};
    c[ImGuiCol_HeaderActive]=edge;
    c[ImGuiCol_TitleBg]=panel; c[ImGuiCol_TitleBgActive]=edge;
    c[ImGuiCol_TableHeaderBg]=panel;
    c[ImGuiCol_TableBorderStrong]=edge;
    c[ImGuiCol_TableRowBgAlt]={.19f,.24f,.18f,.68f};
    c[ImGuiCol_CheckMark]=moss;
    c[ImGuiCol_SliderGrab]=moss; c[ImGuiCol_SliderGrabActive]=moss;
    c[ImGuiCol_NavCursor]=moss;
}
inline bool button(const char* label, ImVec2 size={}, bool primary=false) {
    if (primary) {
        ImGui::PushStyleColor(ImGuiCol_Text,ink);
        ImGui::PushStyleColor(ImGuiCol_Button,moss);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,ImVec4{.93f,.97f,.74f,1});
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,ImVec4{.74f,.83f,.52f,1});
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,primary ? 0.f : 1.f);
    const bool clicked=ImGui::Button(label,size);
    ImGui::PopStyleVar();
    if (primary) ImGui::PopStyleColor(4);
    return clicked;
}
inline void centerText(const char* text, float width, float size=0, ImVec4 tint=light) {
    const auto x=ImGui::GetCursorPosX();
    ImGui::PushFont(nullptr,size);
    ImGui::SetCursorPosX(x+std::max(0.f,(width-ImGui::CalcTextSize(text).x)*.5f));
    ImGui::TextColored(tint,"%s",text);
    ImGui::PopFont();
}
inline void lcd(float width,float height) {
    const auto p=ImGui::GetCursorScreenPos();
    auto* dl=ImGui::GetWindowDrawList();
    const ImVec2 p2{p.x+width,p.y+height};
    dl->AddRectFilled(p,p2,IM_COL32(23,36,23,255),13);
    dl->AddRect(p,p2,color(edge),13);
    constexpr int cols=90;
    const float step=(width-22)/cols;
    const int rows=std::max(1,int((height-22)/step));
    const auto x=p.x+11, y=p.y+(height-float(rows)*step)*.5f;
    dl->AddRectFilled({x,y},{x+cols*step,y+rows*step},IM_COL32(36,57,55,255));
    const auto pixel=[&](int i,int j,ImU32 c) {
        const float u=std::round(x+i*step), v=std::round(y+j*step);
        dl->AddRectFilled({u,v},{std::round(x+(i+1)*step),std::round(y+(j+1)*step)},c);
    };
    for (int i=0;i<cols;++i) {
        const int far=int(rows*(.52+.12*std::sin(i*.18)+.05*std::cos(i*.38)));
        const int near=int(rows*(.72+.07*std::sin(.25*i+3)));
        const int moonY=int(rows*.33), moonR=std::min(5,rows/5);
        for (int j=0;j<rows;++j) {
            if (j>=int(rows*.89)) pixel(i,j,((i*3+j)%7==0)?IM_COL32(153,168,104,255):IM_COL32(127,149,91,255));
            else if (j>=near) pixel(i,j,IM_COL32(90,115,85,255));
            else if (j>=far) pixel(i,j,IM_COL32(54,80,70,255));
            else if ((i-60)*(i-60)+(j-moonY)*(j-moonY)<=moonR*moonR) pixel(i,j,IM_COL32(222,229,157,255));
            else if ((i==11&&j==4)||(i==35&&j==7)||(i==77&&j==5)) pixel(i,j,IM_COL32(160,183,129,255));
        }
    }
    ImGui::Dummy({width,height});
}
}
