#pragma once
// Windows desktop chrome only. The video window presents on its own swap chain.
namespace chrome {
// Owner-draw callbacks receive a DC whose origin can be in the middle of
// a list. Keep the original logical coordinates, draw only the dirty part,
// and publish the fully painted pixels in a single copy. Each caller fills
// its whole logical rectangle, including the area outside rounded corners.
template <class Paint> void buffered(HDC target, RECT area, Paint paint) {
    RECT clip{};
    if (!target || IsRectEmpty(&area))
        return;
    if (GetClipBox(target, &clip) != ERROR && !IntersectRect(&area, &clip, &area))
        return;
    int width = area.right - area.left, height = area.bottom - area.top;
    auto dc = CreateCompatibleDC(target);
    auto image = dc ? CreateCompatibleBitmap(target, width, height) : nullptr;
    auto before = image ? SelectObject(dc, image) : nullptr;
    bool ready = before && before != HGDI_ERROR;
    bool sent = false;
    if (ready && SetViewportOrgEx(dc, -area.left, -area.top, nullptr)) {
        paint(dc);
        sent = BitBlt(target, area.left, area.top, width, height, dc, area.left, area.top, SRCCOPY);
    }
    if (ready)
        SelectObject(dc, before);
    if (image)
        DeleteObject(image);
    if (dc)
        DeleteDC(dc);
    // Low GDI resources must not leave the control blank.
    if (!sent)
        paint(target);
}
// For non-editable labels and buttons only. WM_SETTEXT can synchronously
// paint even when the string did not change.
static void label(HWND w, const wstring& value) {
    if (w && rawText(w) != value)
        SetWindowTextW(w, value.c_str());
}
static void label(HWND parent, int id, const wstring& value) {
    label(GetDlgItem(parent, id), value);
}
static void enable(HWND w, bool enabled) {
    if (w && bool(IsWindowEnabled(w)) != enabled)
        EnableWindow(w, enabled);
}
static void check(HWND w, int id, bool checked) {
    if (IsDlgButtonChecked(w, id) != unsigned(checked))
        CheckDlgButton(w, id, checked);
}
} // namespace chrome
