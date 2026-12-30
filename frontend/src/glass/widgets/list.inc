// A list of rows in a panel. One plate slides to the row under the mouse, its text turns light, and the plate fades
// away when the mouse leaves. Used as:
//     Glass::BeginList("CONNECTED");
//     if (Glass::ListItem("headset", row)) ...clicked...
//     Glass::EndList();

struct ListState {
    float top = 0, bottom = 0, strength = 0;   // the plate, from the top of the first row
};
struct OpenList {
    ListStyle style;
    ImGuiID id;
    float x, w, first, half, more;             // more: how much less the gap is than usual; half: how far the plate reaches out above and below a row
    bool hovered = false;
    float to_top = 0, to_bottom = 0;
};
static std::unordered_map<ImGuiID, ListState> g_list_states;
static std::vector<OpenList> g_open_lists;

static ImU32 BlendCol(ImU32 a, ImU32 b, float t) {
    const ImVec4 x = ImGui::ColorConvertU32ToFloat4(a), y = ImGui::ColorConvertU32ToFloat4(b);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(x.x + (y.x - x.x) * t, x.y + (y.y - x.y) * t, x.z + (y.z - x.z) * t, x.w + (y.w - x.w) * t));
}
static void MoveDown(float by) { const ImVec2 at = ImGui::GetCursorScreenPos(); ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + by)); }

void BeginList(const char* title, const ListStyle& style) {
    OpenList l;
    l.style = style;
    l.id = ImGui::GetID(title);
    ImGui::PushID(title);
    l.x = ImGui::GetCursorScreenPos().x;
    l.w = ImGui::GetContentRegionAvail().x;
    BeginPanel(title);
    const ImVec2 usual = ImGui::GetStyle().ItemSpacing;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(usual.x, style.gap < 0 ? usual.y : US(style.gap)));
    l.half = ImGui::GetStyle().ItemSpacing.y * 0.5f - 0.5f;   // so that two neighbours almost touch
    l.more = usual.y - ImGui::GetStyle().ItemSpacing.y;
    // The first and last row sit where the plate is as far from the panel's top and bottom as from its sides.
    MoveDown(style.inset + l.half - kPanelPadY * g_density);
    l.first = ImGui::GetCursorScreenPos().y;
    g_open_lists.push_back(l);
}

bool ListItem(const char* id, const ListRow& row) {
    OpenList* l = g_open_lists.empty() ? nullptr : &g_open_lists.back();
    const ListStyle usual, &style = l ? l->style : usual;
    const float w = ImGui::GetContentRegionAvail().x, h = US(row.height > 0 ? row.height : row.note ? style.row_note : style.row);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool live = !row.disabled && (row.clickable || row.hover);
    bool clicked = false, under = false;
    float on = 0.0f;
    if (l) {
        const float y0 = at.y - l->half, y1 = at.y + h + l->half;
        if (live) {
            ImGui::SetCursorScreenPos(ImVec2(l->x + style.inset, y0));
            ImGui::SetNextItemAllowOverlap();   // for a button on the row
            const bool pressed = ImGui::InvisibleButton(id, ImVec2(l->w - style.inset * 2.0f, y1 - y0));
            under = ImGui::IsItemHovered();
            if (style.hover && under) { l->hovered = true; l->to_top = y0 - l->first; l->to_bottom = y1 - l->first; }
            clicked = pressed && row.clickable;
            if (clicked && style.sound) PlaySfx(Sfx::SegmentSelect);
            ImGui::SetCursorScreenPos(at);
        }
        const ListState& s = g_list_states[l->id];   // how much of the row the plate covers
        on = s.strength * Clampf((std::min(s.bottom, y1 - l->first) - std::max(s.top, y0 - l->first)) / (y1 - y0), 0.0f, 1.0f);
    } else if (row.clickable && !row.disabled) {
        ImGui::SetNextItemAllowOverlap();
        clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
        under = ImGui::IsItemHovered();
        ImGui::SetCursorScreenPos(at);
    }
    ImGui::Dummy(ImVec2(w, h));   // ImGui::GetItemRectMin/Max tell where the row is

    const float faint = row.disabled ? 0.5f : 1.0f;
    auto color = [&](ImU32 c) { return ImGui::GetColorU32(BlendCol(c, style.text_on, on), faint); };
    const ImU32 ink = color(kInk), soft = color(kInkSoft);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight(), cy = at.y + h * 0.5f, icon = at.x + US(style.icon_x);
    if (row.picture) {   // on whole pixels, or it would blur
        const ImVec2 from(std::round(icon - row.picture_size.x * 0.5f), std::round(cy - row.picture_size.y * 0.5f));
        dl->AddImage(row.picture, from, ImVec2(from.x + row.picture_size.x, from.y + row.picture_size.y), ImVec2(0, 0), ImVec2(1, 1), ink);
    } else if (row.icon != Icon::None) DrawIcon(dl, row.icon, ImVec2(icon, cy), US(style.icon), ink, 2.0f);
    const float x = at.x + US(style.text_x);
    dl->AddText(ImVec2(x, std::floor(cy - line * (row.note ? 1.1f : 0.5f))), ink, row.title);
    if (row.note) dl->AddText(ImVec2(x, std::floor(cy + line * 0.15f)), soft, row.note);
    if (under && row.clickable && row.action)
        dl->AddText(ImVec2(std::floor(at.x + w - US(18.0f) - ImGui::CalcTextSize(row.action).x), std::floor(cy - line * 0.5f)), ink, row.action);
    else if (row.state && *row.state) {
        const float sx = std::floor(at.x + w - US(18.0f) - ImGui::CalcTextSize(row.state).x);
        dl->AddText(ImVec2(sx, std::floor(cy - line * 0.5f)), soft, row.state);
        if (row.dot) dl->AddCircleFilled(ImVec2(sx - US(12.0f), cy), US(3.6f), ImGui::GetColorU32(row.dot, faint), 16);
    }
    if (row.battery >= 0) {
        // Reserve the full status width even when hovering shows the shorter action.
        const float gap = std::max(US(142.0f), US(48.0f) + (row.state ? ImGui::CalcTextSize(row.state).x : 0.0f));
        const float bw = US(20.0f), bh = US(10.0f), bx = std::floor(at.x + w - gap - bw), by = std::floor(cy - bh * 0.5f);
        const ImU32 fill = row.battery_color ? ImGui::GetColorU32(row.battery_color, faint) : soft;
        dl->AddRect(ImVec2(bx, by), ImVec2(bx + bw, by + bh), soft, US(3.0f), 0, US(1.2f));
        dl->AddRectFilled(ImVec2(bx + bw + US(1.0f), cy - US(2.0f)), ImVec2(bx + bw + US(2.6f), cy + US(2.0f)), soft, US(1.0f));
        const float in = US(2.2f), full = bw - in * 2.0f, part = full * Clampf(row.battery / 100.0f, 0.0f, 1.0f);
        if (part > 0.5f) dl->AddRectFilled(ImVec2(bx + in, by + in), ImVec2(bx + in + part, by + bh - in), fill, US(1.2f));
        dl->AddText(ImVec2(std::floor(bx - US(8.0f) - ImGui::CalcTextSize(row.battery_text).x), std::floor(cy - line * 0.5f)), soft, row.battery_text);
    }
    return clicked;
}

void EndList() {
    const OpenList l = g_open_lists.back();
    g_open_lists.pop_back();
    ListState& s = g_list_states[l.id];
    const float slide = Clampf(Dt() * l.style.slide, 0.0f, 1.0f);
    if (l.hovered && s.strength < 0.05f) { s.top = l.to_top; s.bottom = l.to_bottom; }   // appears where the mouse is
    else if (l.hovered) { s.top += (l.to_top - s.top) * slide; s.bottom += (l.to_bottom - s.bottom) * slide; }
    s.strength += ((l.hovered ? 1.0f : 0.0f) - s.strength) * Clampf(Dt() * l.style.fade, 0.0f, 1.0f);
    if (s.strength > 0.01f) {
        Primitive p;
        p.cx = l.x + l.w * 0.5f; p.cy = l.first + (s.top + s.bottom) * 0.5f;
        p.hw = l.w * 0.5f - l.style.inset; p.hh = (s.bottom - s.top) * 0.5f;
        p.corner_radius = l.style.corner; p.fade = s.strength; p.material = l.style.material;
        g->Submit(p);
    }
    MoveDown(l.style.inset + l.half - kPanelPadY * g_density + l.more);
    ImGui::PopStyleVar();
    EndPanel();
    ImGui::PopID();
}

int List(const char* title, const ListRow* rows, int count, const ListStyle& style) {
    int clicked = -1;
    BeginList(title, style);
    for (int i = 0; i < count; ++i) {
        ImGui::PushID(i);
        if (ListItem("row", rows[i])) clicked = i;
        ImGui::PopID();
    }
    EndList();
    return clicked;
}
