#pragma once

namespace temper {
// Shipped in the executable, sourced once by Vim at startup. The channel
// only publishes display data. Keys, mappings and input methods stay in VTE.
inline constexpr char vim_bridge[] = R"VIM(vim9script
var socket = 'unix:' .. expand('<sfile>:p:h') .. '/view'
var wire = ch_open(socket, {mode: 'raw', noblock: true})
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

def Display(info: dict<any>): list<any>
    var styles: dict<any> = {}
    styles['0'] = Style(hlID('Normal'))
    var rows: list<any> = []
    var budget = 20000
    for lnum in range(info.topline, info.botline)
        var text = getline(lnum)
        budget -= len(text)
        if text =~# '[\u0590-\u08ff\u200e-\u200f\u2028-\u202e\u2066-\u2069]'
            return []
        endif
        if budget < 0 || len(text) > 4096 || text =~# '[\x00-\x08\x0a-\x1f\x7f]' || foldclosed(lnum) >= 0
            return []
        endif
        var pos = screenpos(info.winid, lnum, 1)
        var left = info.wincol + info.textoff
        var width = info.width - info.textoff
        var row = pos.row
        if pos.col != left || row == 0 || (!&wrap && strdisplaywidth(text) > width)
            return []
        endif
        var runs: list<any> = []
        var group = -1
        var chunk = ''
        var col = 0
        var offset = 0
        var byte = 1
        for char in split(text, '\zs')
            var id = synIDtrans(synID(lnum, byte, 1))
            var cells = strdisplaywidth(char, offset)
            var wrap = col + cells > width
            if id != group || char == "\t" || wrap
                if !empty(chunk)
                    var runwidth = strdisplaywidth(chunk)
                    runs->add([col - runwidth, runwidth, group, chunk])
                    chunk = ''
                endif
                if !has_key(styles, id)
                    styles[id] = Style(id)
                endif
                group = id
            endif
            if wrap
                if &linebreak || &breakindent || &showbreak != '' || char == "\t"
                    return []
                endif
                var next = screenpos(info.winid, lnum, byte)
                if next.row != row + 1 || next.col < info.wincol
                    return []
                endif
                rows->add([row, left, width, runs])
                row = next.row
                left = next.col
                width = info.width + info.wincol - left
                runs = []
                col = 0
            endif
            if char != "\t"
                chunk ..= char
            endif
            byte += len(char)
            col += cells
            offset += cells
        endfor
        if !empty(chunk)
            var runwidth = strdisplaywidth(chunk)
            runs->add([col - runwidth, runwidth, group, chunk])
        endif
        rows->add([row, left, width, runs])
    endfor
    return [styles, rows]
enddef

def Fallback()
    if previous != 'vte'
        ch_sendraw(wire, "[0]\n")
        previous = 'vte'
    endif
enddef

def Refresh(timer: number)
    if ch_status(wire) != 'open'
        timer_stop(timer)
        return
    endif
    try
        var m = mode(1)
        if index(['n', 'i', 'R'], m) < 0 || &buftype != '' || &encoding != 'utf-8'
                || &diff || &list || &conceallevel || &rightleft || &spell
                || &cursorcolumn || &colorcolumn != '' || &cursorline || pumvisible()
                || (v:hlsearch && !empty(@/)) || !empty(getmatches()) || (exists('*popup_list') && !empty(popup_list()))
            Fallback()
            return
        endif
        var w = getwininfo(win_getid())[0]
        if w.leftcol > 0 || w.botline < w.topline || w.height > 200 || &columns > 600
            Fallback()
            return
        endif
        var key = string([w.winid, w.bufnr, b:changedtick, w.winrow, w.wincol, w.height, w.width,
                          w.topline, w.botline, w.textoff, &columns, &lines, &tabstop, &syntax,
                          &background, get(g:, 'colors_name', '')])
        var cursor = [screenrow(), screencol(), m, line('.'), col('.')]
        var packet: list<any> = []
        if previous != key
            # Avoid resampling a large or unsupported viewport on every timer.
            if key == retryKey && retryDelay > 0
                retryDelay -= 1
                return
            endif
            var data = Display(w)
            if empty(data)
                retryKey = key
                retryDelay = 12
                Fallback()
                return
            endif
            packet = [1, cursor, &columns, &lines, data[0], data[1]]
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
        ch_sendraw(wire, json_encode(packet) .. "\n")
    catch
        Fallback()
    endtry
enddef

if ch_status(wire) == 'open'
    timer_start(25, Refresh, {repeat: -1})
endif
)VIM";
} // namespace temper
