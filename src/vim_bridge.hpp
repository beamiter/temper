#pragma once

namespace temper {
// Shipped in the executable, sourced once by Vim at startup. The channel
// only publishes display data. Keys, mappings and input methods stay in VTE.
inline constexpr char vim_bridge[] = R"VIM(vim9script
var socket = 'unix:' .. expand('<sfile>:p:h') .. '/view'
var wire = ch_open(socket, {mode: 'raw', noblock: true})
# VTE can keep the initial 24-row scroll region after a resize. When
# Vim clears the full screen, restore full-height scrolling in the same
# output stream, before any rows are drawn. Leave custom termcaps alone.
if &term ==# 'xterm-256color' && &t_cl ==# "\e[H\e[2J"
    &t_cl = "\e[r" .. &t_cl
endif
var previous = ''
var lastCursor = ''
var heartbeat = 0
var retryKey = ''
var retryDelay = 0

def Style(id: number): list<any>
    var flags = 0
    var bit = 1
    for attr in ['bold', 'italic', 'underline', 'undercurl', 'strike', 'reverse']
        if synIDattr(id, attr, 'gui') == '1'
            flags += bit
        endif
        bit *= 2
    endfor
    return [synIDattr(id, 'fg', 'gui'), synIDattr(id, 'bg', 'gui'), flags]
enddef

# Window-local APIs (syntax, folds, options and display widths) need the
# correct current window. win_execute() restores focus without WinEnter.
var sid = expand('<SID>')
var views: list<any> = []
var signatures: list<any> = []
var styles: dict<any> = {}
var rows: list<any> = []
var budget = 0
var failed = false
var active = 0
var activeBuffer = 0
var current: dict<any> = {}
var visual: list<any> = []

def Inspect()
    var w = getwininfo(win_getid())[0]
    if &buftype != '' || &diff || &list || &conceallevel || &rightleft || &spell
            || &cursorcolumn || &colorcolumn != '' || &cursorline || !empty(getmatches())
            || w.botline < w.topline || w.height > 200 || w.width <= w.textoff || w.winbar
            || get(winsaveview(), 'skipcol', 0) != 0 || (&wrap && w.leftcol > 0)
        failed = true
        return
    endif
    var visible: list<any> = []
    var lnum = w.topline
    while lnum <= w.botline
        if len(visible) >= w.height
            failed = true
            return
        endif
        var last = &foldenable ? foldclosedend(lnum) : -1
        visible->add([lnum, last])
        lnum = last < 0 ? lnum + 1 : last + 1
    endwhile
    views->add({info: w, visible: visible})
    signatures->add([w.winid, w.bufnr, b:changedtick, w.winrow, w.wincol, w.height, w.width,
        w.textoff, w.leftcol, visible, &wrap, &linebreak, &breakindent, &showbreak,
        &tabstop, &vartabstop, &syntax, &foldtext, &fillchars])
enddef

def Register(id: number): number
    if !has_key(styles, id)
        styles[id] = Style(id)
    endif
    return id
enddef

# Selection bounds in zero-based display cells, not character or byte offsets.
# Sampling the two endpoints keeps a whole-file selection bounded.
def Selection(m: string): list<any>
    if index(['v', 'V', 'b'], m) < 0
        return []
    endif
    var a = line('v')
    var b = line('.')
    if m == 'V'
        return [m, min([a, b]), max([a, b]), 0, 0]
    endif
    var x = virtcol('v', 1)
    var y = virtcol('.', 1)
    if m == 'b'
        var right = max([x[1], y[1]])
        if getcurpos()[4] == 2147483647
            right = 2147483647
        elseif &selection == 'exclusive' && x[0] != y[0]
            right = max([x[0], y[0]]) - 1
        endif
        return [m, min([a, b]), max([a, b]), min([x[0], y[0]]) - 1, right]
    endif
    if a > b || (a == b && x[0] > y[0])
        [a, b] = [b, a]
        [x, y] = [y, x]
    endif
    var end = &selection == 'exclusive' && (a != b || x[0] != y[0]) ? y[0] - 1 : y[1]
    return [m, a, b, x[0] - 1, end]
enddef

def Span(w: dict<any>, n: number, size: number): list<number>
    # Vim shows a selection in every view of this buffer. The cursor is
    # still owned exclusively by the active window.
    if activeBuffer != w.bufnr || empty(visual) || n < visual[1] || n > visual[2]
        return []
    endif
    if visual[0] == 'V'
        return [0, size + 1]
    elseif visual[0] == 'b'
        return [visual[3], min([size, visual[4]])]
    endif
    return [n == visual[1] ? visual[3] : 0, n == visual[2] ? visual[4] : size + 1]
enddef

def AddRow(row: number, left: number, width: number, runs: list<any>, origin: number, span: list<number>)
    var band: list<any> = [row, left, width, runs]
    if !empty(span)
        var first = max([0, span[0] - origin])
        var last = min([width, span[1] - origin])
        if last > first
            band->add([first, last - first, Register(synIDtrans(hlID('Visual')))])
        endif
    endif
    rows->add(band)
enddef

def Safe(text: string): bool
    return text !~# '[\x00-\x08\x0a-\x1f\x7f\u0080-\u009f\u0590-\u08ff\u200e-\u200f\u2028-\u202e\u2066-\u2069]'
enddef

def ScreenCells(row: number, left: number, width: number): string
    var text = ''
    var cells = 0
    while cells < width
        var glyph = screenstring(row, left + cells)
        var step = strdisplaywidth(glyph)
        if step < 1 || step > 2 || len(text) > 4096
            return ''
        endif
        text ..= glyph
        cells += step
    endwhile
    return cells == width && len(text) <= 4096 && Safe(text) ? text : ''
enddef

def Fold(w: dict<any>, n: number, last: number, row: number): bool
    var left = w.wincol + w.textoff
    var width = w.width - w.textoff
    var pos = screenpos(w.winid, n, 1)
    if pos.row != row || pos.col != left
        return false
    endif
    var span: list<number> = []
    if w.bufnr == activeBuffer && !empty(visual) && n <= visual[2] && last >= visual[1]
        if visual[0] != 'V'
            return false
        endif
        span = [0, width]
    endif
    # Sample the displayed fold label and fill cells without evaluating the
    # user's foldtext expression a second time or reading any hidden lines.
    var text = ScreenCells(row, left, width)
    budget -= len(text)
    if empty(text) || budget < 0
        return false
    endif
    var group = Register(synIDtrans(hlID('Folded')))
    AddRow(row, left, width, [[0, width, group, text]], 0, span)
    return true
enddef

def Display(): bool
    var w = current.info
    var bottom = w.winrow + w.height
    var row = w.winrow
    for pair in current.visible
        if row >= bottom
            return false
        endif
        var lnum = pair[0]
        if pair[1] >= 0
            if !Fold(w, lnum, pair[1], row)
                return false
            endif
            row += 1
            continue
        endif
        var text = getline(lnum)
        budget -= len(text)
        if budget < 0 || len(text) > 4096 || !Safe(text)
            return false
        endif
        var left = w.wincol + w.textoff
        var width = w.width - w.textoff
        if !w.leftcol
            var pos = screenpos(w.winid, lnum, 1)
            if pos.col != left || pos.row != row
                return false
            endif
        endif
        var span = Span(w, lnum, strdisplaywidth(text))
        var origin = w.leftcol
        var runs: list<any> = []
        var group = -1
        var chunk = ''
        var start = 0
        var offset = 0
        var byte = 1
        for char in split(text, '\zs')
            var col = offset - origin
            if !&wrap && col >= width
                break
            endif
            var cells = strdisplaywidth(char, offset)
            if col + cells <= 0
                offset += cells
                byte += len(char)
                continue
            endif
            var id = synIDtrans(synID(lnum, byte, 1))
            var wrap = col + cells > width
            if id != group || char == "\t" || wrap
                if !empty(chunk)
                    runs->add([start, col - start, group, chunk])
                    chunk = ''
                endif
                group = Register(id)
            endif
            if wrap && &wrap
                if &linebreak || &breakindent || &showbreak != '' || char == "\t" || col != width
                    return false
                endif
                var next = screenpos(w.winid, lnum, byte)
                if next.row != row + 1 || next.row >= bottom || next.col < w.wincol
                    return false
                endif
                AddRow(row, left, width, runs, origin, span)
                row = next.row
                left = next.col
                width = w.width + w.wincol - left
                runs = []
                origin = offset
                col = 0
            endif
            if char != "\t"
                if col < 0 || col + cells > width || cells <= 0
                    return false
                endif
                if empty(chunk)
                    start = col
                endif
                chunk ..= char
            endif
            byte += len(char)
            offset += cells
        endfor
        if !empty(chunk)
            runs->add([start, offset - origin - start, group, chunk])
        endif
        AddRow(row, left, width, runs, origin, span)
        row += 1
    endfor
    return true
enddef

def Render()
    failed = !Display()
enddef

def Visit(id: number, rendering: bool)
    if id != active
        win_execute(id, 'noautocmd call ' .. sid .. (rendering ? 'Render()' : 'Inspect()'))
    elseif rendering
        Render()
    else
        Inspect()
    endif
enddef

def Fallback()
    if previous != 'vte'
        ch_sendraw(wire, "[0]\n")
        previous = 'vte'
    endif
enddef

def HasPopup(): bool
    if pumvisible()
        return true
    endif
    if exists('*popup_list')
        for id in popup_list()
            if get(popup_getpos(id), 'visible', 1)
                return true
            endif
        endfor
    endif
    return false
enddef

# The selected index includes candidates hidden by the current prefix.
# Keep indices in filtered order. The terminal keeps any unsupported layout.
def Completion(menu: dict<any>): list<number>
    if mode(1) !~# '^i' || menu.size > 256 || menu.height < 1 || menu.height > 64
            || menu.width < 1 || menu.width > 511 || menu.size < menu.height
            || (menu.size > menu.height) != !!menu.scrollbar
            || menu.row < 0 || menu.row + menu.height > &lines || menu.col < 0
            || menu.col + menu.width + (menu.scrollbar ? 1 : 0) > &columns
            || menu.height * (menu.width + (menu.col > 0 ? 1 : 0) + (menu.scrollbar ? 1 : 0)) > 2048
            || &completeopt =~# '\<fuzzy\>' || &rightleft
        throw 'Unsupported completion geometry'
    endif
    for opt in ['pumborder', 'pumshadow', 'pumopt']
        if exists('+' .. opt) && !empty(eval('&' .. opt))
            throw 'Decorated completion menu'
        endif
    endfor
    if (exists('+completeitemalign') && index(['', 'abbr,kind,menu'], eval('&completeitemalign')) < 0)
            || (exists('+pumopacity') && index([0, 100], eval('&pumopacity')) < 0)
        throw 'Custom completion layout'
    endif

    var info = complete_info(['items', 'matches', 'selected'])
    var items = info.items
    if len(items) > 512 || len(items) < menu.size || info.selected < -1 || info.selected >= len(items)
        throw 'Inconsistent completion entries'
    endif
    var filtered = len(items) != menu.size
    var selected = -1
    var fields: list<list<string>> = []
    var wordWidth = 0
    var kindWidth = 0
    var bytes = 65536
    for i in range(len(items))
        var item = items[i]
        if filtered && !get(item, 'match', false)
            continue
        endif
        if info.selected == i
            selected = len(fields)
        endif
        var name = empty(item.abbr) ? item.word : item.abbr
        var columns = [name, item.kind, item.menu]
        for text in columns
            bytes -= len(text)
            if len(text) > 2048 || bytes < 0 || !Safe(text) || text =~# '[\t\u200b-\u200d\ufeff]'
                throw 'Unsupported completion label'
            endif
        endfor
        wordWidth = max([wordWidth, strdisplaywidth(name)])
        if !empty(item.kind)
            kindWidth = max([kindWidth, 1 + strdisplaywidth(item.kind)])
        endif
        fields->add(columns)
    endfor
    if len(fields) != menu.size || (info.selected >= 0 && selected < 0)
        throw 'Cannot map filtered completion selection'
    endif
    if !menu.scrollbar
        return [selected, 0, 0]
    endif

    # Vim has no API for the first visible row. Match its rendered cells
    # against consecutive complete labels, even when nothing is selected.
    var labels: list<string> = []
    for parts in fields
        var value = parts[0]
        if !empty(parts[1])
            value ..= repeat(' ', wordWidth + 1 - strdisplaywidth(value)) .. parts[1]
        endif
        if !empty(parts[2])
            value ..= repeat(' ', wordWidth + 1 + kindWidth - strdisplaywidth(value)) .. parts[2]
        endif
        if strdisplaywidth(value) > menu.width
            throw 'Clipped completion label'
        endif
        labels->add(trim(value, ' ', 2))
    endfor
    var seen: list<string> = []
    for offset in range(menu.height)
        var shown = ScreenCells(menu.row + 1 + offset, menu.col + 1, menu.width)
        if empty(shown)
            throw 'Unreadable completion row'
        endif
        seen->add(trim(shown, ' ', 2))
    endfor
    var first = -1
    var travel = menu.size - menu.height
    for start in range(travel + 1)
        if labels[start] ==# seen[0] && labels[start : start + menu.height - 1] ==# seen
            if first >= 0
                throw 'Ambiguous completion page'
            endif
            first = start
        endif
    endfor
    if first < 0 || (selected >= 0 && (selected < first || selected >= first + menu.height))
        throw 'Completion page does not match selection'
    endif
    var grip = max([1, menu.height * menu.height / menu.size])
    var thumb = (first * (menu.height - grip) + travel / 2) / travel
    return [selected < 0 ? -1 : selected - first, thumb, grip]
enddef

# Coordinates are absolute screen cells. Vim has already resolved the
# text, including abbreviations, CJK widths and overlapping windows.
# Sample only small plain overlays. Decorated surfaces stay with VTE.
def Overlays(): list<any>
    var layers: list<any> = []
    if exists('*popup_list')
        for id in popup_list()
            var p = popup_getpos(id)
            if !get(p, 'visible', 0)
                continue
            endif
            var opts = popup_getoptions(id)
            if p.width != p.core_width || p.height != p.core_height || p.scrollbar
                    || opts.cursorline || !empty(get(opts, 'mask', [])) || get(opts, 'close', '') == 'button'
                failed = true
                return []
            endif
            var group = empty(opts.highlight) ? 'Pmenu' : opts.highlight
            layers->add([opts.zindex, id, p.line, p.col, p.width, p.height, group, -1, 0, 0])
        endfor
    endif
    if pumvisible()
        var menu = pum_getpos()
        var page = Completion(menu)
        var margin = menu.col > 0 ? 1 : 0
        layers->add([100, 2147483647, menu.row + 1, menu.col + 1 - margin,
            menu.width + margin, menu.height, 'Pmenu', page[0], page[1], page[2]])
    endif
    if empty(layers)
        return []
    endif
    # At equal z-index the older popup is on top. The menu is below
    # popups at 100 and above all lower layers.
    layers->sort((a, b) => a[0] == b[0] ? b[1] - a[1] : a[0] - b[0])
    var result: list<any> = []
    var remaining = 2048
    for layer in layers
        var top = layer[2]
        var left = layer[3]
        var width = layer[4]
        var height = layer[5]
        var scrolling = layer[9] > 0
        var extent = width + (scrolling ? 1 : 0)
        remaining -= extent * height
        if remaining < 0 || width < 1 || height < 1 || top < 1 || left < 1
                || top + height - 1 > &lines || left + extent - 1 > &columns
                || len(result) + (scrolling ? 2 : 1) * height > 128
            failed = true
            return []
        endif
        for i in range(height)
            var label = ScreenCells(top + i, left, width)
            var style = synIDtrans(hlID(i == layer[7] ? 'PmenuSel' : layer[6]))
            if style <= 0 || empty(label)
                failed = true
                return []
            endif
            result->add([top + i, left, width, style, label])
            if scrolling
                var thumb = i >= layer[8] && i < layer[8] + layer[9]
                var bar = synIDtrans(hlID(thumb ? 'PmenuThumb' : 'PmenuSbar'))
                if bar <= 0
                    failed = true
                    return []
                endif
                result->add([top + i, left + width, 1, bar, ' '])
            endif
        endfor
    endfor
    return result
enddef

def Refresh(timer: number)
    if ch_status(wire) != 'open'
        timer_stop(timer)
        return
    endif
    try
        var m = mode(1)
        if m == "\<C-V>"
            m = 'b'
        endif
        if (m == 'ic' || m == 'ix') && pumvisible()
            m = 'i'
        endif
        if index(['n', 'i', 'R', 'v', 'V', 'b'], m) < 0 || &encoding != 'utf-8'
                || &columns > 600 || &lines > 1000 || &virtualedit != ''
                || (v:hlsearch && !empty(@/))
            Fallback()
            return
        endif
        var ids = gettabinfo(tabpagenr())[0].windows
        if len(ids) > 12
            Fallback()
            return
        endif
        active = win_getid()
        activeBuffer = bufnr()
        var pos = screenpos(active, line('.'), col('.'))
        if pos.row < 1 || pos.curscol < 1 || pos.curscol > &columns || pos.row > &lines || pos.endcol > &columns
            Fallback()
            return
        endif
        var size = pos.curscol == pos.col && pos.endcol == pos.col + 1 ? 2 : 1
        var cursor = [pos.row, pos.curscol, m, line('.'), col('.'), size]
        visual = Selection(m)
        views = []
        signatures = []
        failed = false
        for id in ids
            Visit(id, false)
            if failed
                Fallback()
                return
            endif
        endfor
        var overlays = Overlays()
        if failed || len(views) != len(ids)
            Fallback()
            return
        endif
        var key = string([active, signatures, visual, overlays, &columns, &lines, &background, histnr(':'), get(g:, 'colors_name', '')])
        var packet: list<any> = []
        if previous == key && heartbeat >= 5
            for id in keys(styles)
                if styles[id] != Style(id == '0' ? hlID('Normal') : str2nr(id))
                    previous = ''
                    break
                endif
            endfor
        endif
        if previous != key
            if key == retryKey && retryDelay > 0
                retryDelay -= 1
                Fallback()
                return
            endif
            styles = {}
            styles['0'] = Style(hlID('Normal'))
            for item in overlays
                Register(item[3])
            endfor
            rows = []
            budget = 20000
            for w in views
                current = w
                Visit(w.info.winid, true)
                if failed
                    break
                endif
            endfor
            if failed || empty(rows) || len(rows) > 1024 || len(styles) > 1024
                retryKey = key
                retryDelay = 12
                Fallback()
                return
            endif
            packet = [1, cursor, &columns, &lines, styles, rows, overlays]
            previous = key
            retryKey = ''
        else
            heartbeat += 1
            if string(cursor) == lastCursor && heartbeat < 6
                return
            endif
            packet = [2, cursor]
        endif
        lastCursor = string(cursor)
        heartbeat = 0
        var payload = json_encode(packet)
        if len(payload) > 512 * 1024
            Fallback()
            return
        endif
        ch_sendraw(wire, payload .. "\n")
    catch
        Fallback()
    endtry
enddef

if ch_status(wire) == 'open'
    timer_start(25, Refresh, {repeat: -1})
endif
)VIM";
} // namespace temper
