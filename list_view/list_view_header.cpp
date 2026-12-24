#include "stdafx.h"

#include "list_view.h"
#include "../direct_write_text_out.h"

namespace uih {

using namespace literals::spx;

namespace {

// 自編版新增：深色模式拿掉欄位標題之間的分隔線
// 分隔線是 Windows 深色主題（DarkMode_ItemsView::Header）畫在欄位邊緣的直線，沒有設定可以關，
// 所以主題畫完後，從左右邊緣往內檢查幾個像素，跟這一欄中間顏色不同的直線就用中間的顏色蓋掉
// （滑過、按下的高亮也是取中間的顏色，跟著蓋；欄寬照樣可以拖拉，只是看不到線）
// cover_left／cover_right：這一欄的左邊緣、右邊緣要不要蓋；滑鼠停在某一欄時，那一欄的左右兩條線不蓋
void hide_header_item_dividers(HDC dc, const RECT& rc, bool cover_left, bool cover_right)
{
    const auto max_divider_width = 3_spx;

    if (!cover_left && !cover_right)
        return;

    if (rc.right - rc.left <= max_divider_width * 2 || rc.bottom <= rc.top)
        return;

    const auto middle_y = (rc.top + rc.bottom) / 2;
    const auto background = GetPixel(dc, (rc.left + rc.right) / 2, middle_y);

    if (background == CLR_INVALID)
        return;

    const wil::unique_hbrush brush(CreateSolidBrush(background));
    const auto cover_column = [&](int x) {
        if (GetPixel(dc, x, middle_y) == background)
            return false;

        const RECT column_rect{x, rc.top, x + 1, rc.bottom};
        FillRect(dc, &column_rect, brush.get());
        return true;
    };

    if (cover_right) {
        for (int offset{}; offset < max_divider_width && cover_column(rc.right - 1 - offset); ++offset) {
        }
    }

    if (cover_left) {
        for (int offset{}; offset < max_divider_width && cover_column(rc.left + offset); ++offset) {
        }
    }
}

// 滑鼠座標（標題列的使用者區座標）底下是第幾個標題項目；不在項目或分隔線上傳回 -1
int get_header_item_at(HWND wnd, LPARAM lp)
{
    HDHITTESTINFO info{};
    info.pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
    SendMessage(wnd, HDM_HITTEST, 0, reinterpret_cast<LPARAM>(&info));
    return (info.flags & (HHT_ONHEADER | HHT_ONDIVIDER | HHT_ONDIVOPEN)) ? info.iItem : -1;
}

// 滑鼠移開標題列後，主題的滑過動畫最後一格不一定會再經過自訂繪製，分隔線會殘留，所以動畫結束後再整個重畫一次
constexpr UINT_PTR header_leave_repaint_timer_id = 0x4e48;
constexpr UINT header_leave_repaint_delay_ms = 500;

} // namespace

void ListView::destroy_header()
{
    if (m_wnd_header) {
        DestroyWindow(m_wnd_header);
        m_wnd_header = nullptr;
        m_header_hot_item = -1;
        m_header_font.reset();
    }
}

void ListView::create_header()
{
    // if (m_show_header)
    {
        if (!m_wnd_header) {
            m_header_font.reset(m_header_log_font ? CreateFontIndirect(&*m_header_log_font) : nullptr);
            m_wnd_header = CreateWindowEx(0, WC_HEADER, _T("NGLVH"),
                WS_CHILD | (0) | /*(m_autosize ? 0x0800  : NULL) |*/ HDS_HOTTRACK
                    | (m_allow_header_rearrange ? HDS_DRAGDROP : NULL) | HDS_HORZ | HDS_FULLDRAG
                    | (m_sorting_enabled ? HDS_BUTTONS : 0) | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                0, 0, 0, 0, get_wnd(), HMENU(IDC_HEADER), wil::GetModuleInstanceHandle(), nullptr);

            set_header_window_theme();
            SetWindowFont(m_wnd_header, m_header_font.get(), FALSE);

            // 自編版新增：追蹤滑鼠停在第幾欄。那一欄的左右兩條分隔線不蓋，才看得出哪裡可以拖拉欄寬、點擊排序；
            // 其他欄與滑鼠移開後都蓋回去，標題列就乾乾淨淨
            subclass_window(m_wnd_header,
                [this](auto wnd_proc, auto wnd, auto msg, auto wp, auto lp) -> std::optional<LRESULT> {
                    switch (msg) {
                    case WM_MOUSEMOVE: {
                        TRACKMOUSEEVENT track_mouse_event{sizeof(TRACKMOUSEEVENT), TME_LEAVE, wnd, 0};
                        TrackMouseEvent(&track_mouse_event);

                        // 按著左鍵拖拉欄寬時維持原本的顯示（游標可能已經離開標題列，不能重新判斷）
                        if (wp & MK_LBUTTON)
                            break;

                        const auto item = get_header_item_at(wnd, lp);
                        if (item != m_header_hot_item) {
                            m_header_hot_item = item;
                            InvalidateRect(wnd, nullptr, TRUE);
                        }
                        break;
                    }
                    case WM_MOUSELEAVE:
                        m_header_hot_item = -1;
                        InvalidateRect(wnd, nullptr, TRUE);
                        SetTimer(wnd, header_leave_repaint_timer_id, header_leave_repaint_delay_ms, nullptr);
                        break;
                    case WM_TIMER:
                        if (wp == header_leave_repaint_timer_id) {
                            KillTimer(wnd, header_leave_repaint_timer_id);
                            InvalidateRect(wnd, nullptr, TRUE);
                            return 0;
                        }
                        break;
                    case WM_PAINT:
                        // 每次都整條重畫。只重畫一部分時（例如換資料夾清掉排序箭頭，只畫那一欄加左邊 1 px），
                        // hide_header_item_dividers 讀不到左邊那欄正中間的顏色，分隔線就留在畫面上。
                        // 要在 BeginPaint 之前擴大，這次就會畫到整條，不會先閃一下線
                        InvalidateRect(wnd, nullptr, TRUE);
                        break;
                    }
                    return {};
                });

            if (m_initialised) {
                build_header();
                ShowWindow(m_wnd_header, SW_SHOWNORMAL);
            }
        }
    }
}

void ListView::set_header_window_theme() const
{
    SetWindowTheme(m_wnd_header, m_use_dark_mode ? L"DarkMode_ItemsView" : nullptr, nullptr);
}

void ListView::set_show_header(bool new_value)
{
    if (new_value == m_show_header)
        return;

    m_show_header = new_value;

    if (!m_initialised)
        return;

    if (m_show_header)
        create_header();
    else
        destroy_header();

    invalidate_all();
    on_size();
}

void ListView::reposition_header()
{
    RECT rc;
    GetClientRect(get_wnd(), &rc);
    int cx = RECT_CX(rc);
    RECT rc_header;
    get_header_rect(&rc_header);
    SetWindowPos(m_wnd_header, nullptr, -m_horizontal_scroll_position, 0, cx + m_horizontal_scroll_position,
        RECT_CY(rc_header), SWP_NOZORDER);
}

void ListView::build_header()
{
    if (m_wnd_header) {
        pfc::vartoggle_t<bool> toggle(m_ignore_column_size_change_notification, true);

        size_t header_count = Header_GetItemCount(m_wnd_header);
        for (; header_count; header_count--)
            Header_DeleteItem(m_wnd_header, header_count - 1);

        HDITEM hdi{};
        hdi.mask = HDI_FORMAT | HDI_WIDTH;

        int insertion_index = 0;

        if (const auto indentation = get_total_indentation(); indentation > 0) {
            hdi.fmt = HDF_LEFT;
            hdi.cxy = indentation;
            Header_InsertItem(m_wnd_header, insertion_index++, &hdi);
            m_have_indent_column = true;
        } else
            m_have_indent_column = false;

        for (auto&& [column_index, column] : ranges::views::enumerate(m_columns)) {
            if (column.m_alignment == ALIGN_CENTRE)
                hdi.fmt |= HDF_CENTER;
            else if (column.m_alignment == ALIGN_RIGHT)
                hdi.fmt |= HDF_RIGHT;
            else
                hdi.fmt = HDF_LEFT;

            hdi.cxy = column.m_display_size;

            if (m_sort_column_index && *m_sort_column_index == column_index && m_show_sort_indicators) {
                hdi.fmt |= (m_sort_direction ? HDF_SORTDOWN : HDF_SORTUP);
            }

            if (mmh::is_wine()) {
                const auto text = mmh::to_utf16(column.m_title.c_str());
                hdi.mask |= HDI_TEXT;
                hdi.fmt |= HDF_STRING;
                hdi.pszText = const_cast<LPWSTR>(text.c_str());

                Header_InsertItem(m_wnd_header, insertion_index++, &hdi);
            } else {
                Header_InsertItem(m_wnd_header, insertion_index++, &hdi);
            }
        }
    }
}

std::optional<LRESULT> ListView::on_wm_notify_header(LPNMHDR lpnm)
{
    switch (lpnm->code) {
    case NM_CUSTOMDRAW: {
        const auto lpcd = reinterpret_cast<LPNMCUSTOMDRAW>(lpnm);
        switch (lpcd->dwDrawStage) {
        case CDDS_PREPAINT:
            return CDRF_NOTIFYITEMDRAW;
        case CDDS_ITEMPREPAINT:
            return CDRF_NOTIFYPOSTPAINT;
        case CDDS_ITEMPOSTPAINT: {
            if (mmh::is_wine())
                return CDRF_DODEFAULT;

            if (m_use_dark_mode) {
                // 滑鼠停在第 hot 欄：那一欄的左右邊緣不蓋；左邊那欄的右邊緣、右邊那欄的左邊緣就是它的兩條分隔線，也不蓋
                const auto item = static_cast<int>(lpcd->dwItemSpec);
                const auto hot = m_header_hot_item;
                const auto show_left = hot >= 0 && (item == hot || item == hot + 1);
                const auto show_right = hot >= 0 && (item == hot || item == hot - 1);
                hide_header_item_dividers(lpcd->hdc, lpcd->rc, !show_left, !show_right);
            }

            auto cr{GetTextColor(lpcd->hdc)};

            if (m_header_theme)
                GetThemeColor(m_header_theme.get(), HP_HEADERITEM, 0, TMT_TEXTCOLOR, &cr);

            const auto column_index = get_real_column_index(lpcd->dwItemSpec);

            if (m_header_text_format && column_index) {
                const auto& column = m_columns[*column_index];

                direct_write::text_out_columns_and_styles(*m_header_text_format, get_wnd(), lpcd->hdc,
                    mmh::to_string_view(column.m_title), 0, 4_spx, lpcd->rc, cr,
                    {.align = column.m_alignment, .enable_style_codes = false, .enable_tab_columns = false});
            }

            return CDRF_DODEFAULT;
        }
        default:
            return {};
        }
    }
    case HDN_BEGINTRACKA:
    case HDN_BEGINTRACKW: {
        const auto lpnmh = reinterpret_cast<LPNMHEADERW>(lpnm);

        if (lpnmh->iItem == 0 && m_have_indent_column)
            return get_show_group_info_area() ? FALSE : TRUE;

        if (m_autosize)
            return TRUE;

        return FALSE;
    }
    case HDN_DIVIDERDBLCLICK: {
        if (m_autosize || !m_items_text_format)
            break;

        const auto lpnmh = reinterpret_cast<LPNMHEADERW>(lpnm);

        if (lpnmh->iItem < (m_have_indent_column ? 1 : 0))
            break;

        const size_t internal_column_index = gsl::narrow<size_t>(lpnmh->iItem - (m_have_indent_column ? 1 : 0));

        if (internal_column_index >= m_columns.size())
            break;

        int max_width = 0;

        for (const auto item_index : std::ranges::views::iota(size_t{}, get_item_count()))
            max_width = std::max(max_width, measure_text_width(item_index, internal_column_index));

        m_columns[internal_column_index].m_size = max_width;
        m_columns[internal_column_index].m_display_size = max_width;
        update_header();
        invalidate_all();
        notify_on_column_size_change(internal_column_index, m_columns[internal_column_index].m_size);
        update_scroll_info();
        break;
    }
    case HDN_ITEMCHANGING: {
        if (m_ignore_column_size_change_notification)
            break;

        const auto lpnmh = reinterpret_cast<LPNMHEADERW>(lpnm);

        if (!(lpnmh->pitem->mask & HDI_WIDTH))
            break;

        if (!m_have_indent_column || lpnmh->iItem != 0)
            break;

        const auto min_indent = get_total_indentation() - get_group_info_area_width();

        if (lpnmh->pitem->cxy < min_indent)
            lpnmh->pitem->cxy = min_indent;

        break;
    }
    case HDN_ITEMCHANGED: {
        if (m_ignore_column_size_change_notification)
            break;

        const auto lpnmh = reinterpret_cast<LPNMHEADERW>(lpnm);

        if (!(lpnmh->pitem->mask & HDI_WIDTH) || lpnmh->iItem == -1)
            break;

        if (m_have_indent_column && lpnmh->iItem == 0) {
            if (!get_show_group_info_area())
                break;

            const auto padding = get_total_indentation() - get_group_info_area_width();
            const auto new_size = std::max(0, lpnmh->pitem->cxy - padding);

            if (new_size != get_group_info_area_width())
                notify_on_group_info_area_size_change(new_size);
            break;
        }

        if (!m_autosize) {
            size_t real_index = lpnmh->iItem;

            if (m_have_indent_column)
                --real_index;

            if (real_index < m_columns.size() && m_columns[real_index].m_display_size != lpnmh->pitem->cxy) {
                m_columns[real_index].m_size = lpnmh->pitem->cxy;
                m_columns[real_index].m_display_size = lpnmh->pitem->cxy;
                invalidate_all();
                notify_on_column_size_change(real_index, m_columns[real_index].m_size);
                on_size();
            }
        }
        break;
    }
    case HDN_ITEMCLICK: {
        const auto lpnmh = reinterpret_cast<LPNMHEADERW>(lpnm);
        if (lpnmh->iItem != -1 && (!m_have_indent_column || lpnmh->iItem)) {
            size_t internal_index = lpnmh->iItem;

            if (m_have_indent_column)
                internal_index--;

            if (internal_index < m_columns.size()) {
                const bool is_descending
                    = (m_sort_column_index && *m_sort_column_index == internal_index ? !m_sort_direction : false);
                sort_by_column(internal_index, is_descending);
            }
        }
        break;
    }
    case HDN_ENDDRAG: {
        auto lpnmh = (LPNMHEADER)lpnm;
        if (lpnmh->iButton == 0) {
            if (lpnmh->pitem && (lpnmh->pitem->mask & HDI_ORDER)) {
                int from = lpnmh->iItem;
                int to = lpnmh->pitem->iOrder;
                if (m_have_indent_column) {
                    from--;
                    to--;
                }
                if (to >= 0 && from >= 0 && from != to) {
                    notify_on_header_rearrange(from, to);
                }
            }
        }
    }
        return TRUE;
    }
    return {};
}

void ListView::get_header_rect(LPRECT rc) const
{
    if (m_wnd_header)
        *rc = uih::get_relative_rect(m_wnd_header, get_wnd());
    else {
        GetClientRect(get_wnd(), rc);
        rc->bottom = rc->top;
    }
}

int ListView::get_header_height() const
{
    unsigned ret = 0;
    if (m_wnd_header) {
        RECT rc;
        get_header_rect(&rc);
        ret = RECT_CY(rc);
    }
    return ret;
}

int ListView::calculate_header_height()
{
    unsigned rv = 0;
    if (m_wnd_header) {
        auto font = (HFONT)SendMessage(m_wnd_header, WM_GETFONT, 0, 0);
        rv = uih::get_font_height(font) + m_vertical_item_padding + scale_dpi_value(2);
    }
    return rv;
}

void ListView::update_header()
{
    if (!m_wnd_header)
        return;

    pfc::vartoggle_t<bool> toggle(m_ignore_column_size_change_notification, true);

    const auto indentation = get_total_indentation();
    const auto need_indentation_column = indentation > 0;

    if (m_have_indent_column != need_indentation_column) {
        if (!need_indentation_column) {
            Header_DeleteItem(m_wnd_header, 0);
        } else {
            HDITEM hdi{};
            hdi.mask = HDI_WIDTH;
            hdi.cxy = indentation;
            Header_InsertItem(m_wnd_header, 0, &hdi);
        }
        m_have_indent_column = need_indentation_column;
    } else if (m_have_indent_column) {
        header_set_item_width(m_wnd_header, 0, indentation);
    }

    auto count = gsl::narrow<int>(m_columns.size());

    for (int index{}; index < count; index++) {
        header_set_item_width(m_wnd_header, index + (m_have_indent_column ? 1 : 0), m_columns[index].m_display_size);
    }
}

} // namespace uih
