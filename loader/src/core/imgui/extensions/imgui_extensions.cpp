#include "imgui_extensions.h"


namespace mirage::ui::imgui
{
    void draw_rows_background(const int row_count, const float line_height, const float x1, const float x2, const ImU32 col_even, const ImU32 col_odd)
    {
        // Validate arguments.
        if (row_count <= 0 || line_height <= 0.0f || x2 <= x1)
            return;

        // Preserve the current cursor position.
        const ImVec2 cursor_pos = ImGui::GetCursorPos();

        // Capture the initial screen-space position.
        const ImVec2 origin = ImGui::GetCursorScreenPos();

        // Retrieve the current draw list.
        ImDrawList* draw_list = ImGui::GetWindowDrawList();

        // Clip drawing to visible rows.
        ImGuiListClipper clipper;
        clipper.Begin(row_count, line_height);

        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart;
                 row < clipper.DisplayEnd;
                 ++row)
            {
                // Alternate background colors.
                const ImU32 color = (row & 1)
                    ? col_odd
                    : col_even;

                // Ignore transparent colors.
                if ((color & IM_COL32_A_MASK) == 0)
                    continue;

                // Calculate row bounds.
                const float y1 = origin.y +
                    static_cast<float>(row) * line_height;

                const float y2 = y1 + line_height;

                draw_list->AddRectFilled(
                    ImVec2(x1, y1),
                    ImVec2(x2, y2),
                    color
                );
            }
        }

        clipper.End();

        // Restore cursor position.
        ImGui::SetCursorPos(cursor_pos);
    }
}