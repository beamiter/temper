#pragma once

namespace temper {
// Snapshot and selection are separate messages. Only Vim interprets the
// handles. The picker never submits a command, pattern or diagnostic text.
inline constexpr char vim_pick_script[] = R"VIM(
var pickId = 0
var pickOrigin = 0
var pickKind = 0
var pickList: dict<any> = {}
var pickRows: list<dict<any>> = []

def PickName(buf: number): string
    return buf <= 0 || !bufexists(buf) || getbufvar(buf, '&buftype') !=# ''
        ? '' : fnamemodify(bufname(buf), ':p')
enddef

def Diagnostics(kind: number, fields: dict<any>): dict<any>
    return kind == 4 ? getloclist(0, fields) : getqflist(fields)
enddef

def Gather(kind: number): list<dict<any>>
    var candidates: list<dict<any>> = []
    if kind == 1 || kind == 4 || kind == 7
        pickList = Diagnostics(kind, {id: 0, changedtick: 0, size: 0})
        for i in range(min([pickList.size, 500]))
            var item = Diagnostics(kind, {items: 0, idx: i + 1}).items[0]
            if !item.valid || item.lnum < 1 || item.bufnr <= 0 || !empty(item.pattern)
                    || (kind == 7 && item.bufnr != bufnr())
                continue
            endif
            var text = empty(item.type) ? item.text : item.type .. '  ' .. item.text
            add(candidates, {buf: item.bufnr, index: i + 1, lnum: item.lnum, col: max([1, item.col]), text: text})
        endfor
    elseif kind == 2
        for b in getbufinfo({buflisted: 1})
            var tag = b.bufnr == bufnr() ? 'current' : b.hidden ? 'hidden' : b.loaded ? 'open' : 'listed'
            add(candidates, {buf: b.bufnr, text: printf('%d  %s%s', b.bufnr, tag, b.changed ? '  [+]' : ''),
                lnum: max([1, b.lnum]), col: 1})
            if len(candidates) > 500
                break
            endif
        endfor
    elseif kind == 3
        for win in getwininfo()
            if win.winnr > 0 && !win.quickfix && !win.terminal && win.tabnr > 0
                var text = printf('Tab %d · Window %d%s', win.tabnr, win.winnr,
                    win.winid == win_getid() ? ' · current' : '')
                var pos = getcurpos(win.winid)
                add(candidates, {buf: win.bufnr, win: win.winid, lnum: max([1, pos[1]]), col: max([1, pos[2]]),
                    text: text})
            endif
            if len(candidates) > 500
                break
            endif
        endfor
    elseif kind == 5
        var [changes, next] = getchangelist()
        for entry in reverse(changes)
            if entry.lnum > 0 && entry.lnum <= line('$')
                add(candidates, {buf: bufnr(), lnum: entry.lnum, col: entry.col + 1, text: getline(entry.lnum)})
            endif
        endfor
    elseif kind == 6
        var seen: dict<bool> = {}
        var buffers = getbufinfo({buflisted: 1})
        sort(buffers, (a, b) => b.lastused - a.lastused)
        for b in buffers
            if b.lastused > 0 && b.bufnr != bufnr() && !empty(b.name) && !empty(PickName(b.bufnr))
                seen[b.name] = true
                add(candidates, {buf: b.bufnr, lnum: max([1, b.lnum]), col: 1, text: 'Session'})
            endif
            if len(candidates) > 500
                return candidates
            endif
        endfor
        for path in v:oldfiles[ : 499]
            if path[0] == '/' && !has_key(seen, path) && path !=# expand('%:p')
                seen[path] = true
                add(candidates, {buf: 0, path: path, lnum: 1, col: 1, text: 'Vim history'})
            endif
            if len(candidates) > 500
                break
            endif
        endfor
    elseif kind == 8 && !&modified
        add(candidates, {buf: bufnr(), lnum: line('.'), col: col('.'), text: ''})
    endif
    return candidates
enddef

def ListChoices(id: number, kind: number, token: number)
    NavigationState(0)
    if token != navToken || navContext == ''
        Reply(id, 'changed')
        return
    endif
    pickId = 0
    pickRows = []
    pickList = {}
    if kind == 8 && &modified
        Reply(id, 'modified')
        return
    endif
    var candidates = Gather(kind)
    var clipped = len(candidates) > 500 || get(pickList, 'size', 0) > 500
    var payload: list<string> = []
    var bytes = 0
    for row in candidates
        var path = row.buf == 0 ? row.path : PickName(row.buf)
        if path[0] != '/' || path =~# '[[:cntrl:]]' || len(path) > 4095
            continue
        endif
        var detail = substitute(strcharpart(row.text, 0, 240), '[[:cntrl:]]', ' ', 'g')
        var record = printf("\t%d\t%d\t%s\t%s", row.lnum, row.col, path, detail)
        bytes += len(record)
        if bytes >= 256 * 1024 || len(pickRows) == 500
            clipped = true
            break
        endif
        add(payload, record)
        row.path = path
        row.tick = row.buf == 0 ? 0 : getbufvar(row.buf, 'changedtick')
        row.text = ''
        add(pickRows, row)
    endfor
    pickOrigin = token
    pickKind = kind
    pickId = id
    ch_sendraw(wire, printf("P%d %d%s\n", id, clipped ? 1 : 0, join(payload, '')))
enddef

def Choose(id: number, slot: number, token: number, snapshot: number)
    NavigationState(0)
    if navContext == '' || token != navToken || token != pickOrigin
            || snapshot != pickId || slot < 1 || slot > len(pickRows)
        Reply(id, 'changed')
        return
    endif
    pickId = 0
    var row = pickRows[slot - 1]
    pickRows = []
    if row.buf > 0 && (PickName(row.buf) !=# row.path || getbufvar(row.buf, 'changedtick') != row.tick)
        Reply(id, 'changed')
        return
    endif
    if getftype(row.path) !=# 'file' || !filereadable(row.path) || resolve(row.path) !=# row.path
        Reply(id, 'invalid')
        return
    endif
    if pickKind == 3
        var info = getwininfo(row.win)
        if empty(info) || info[0].bufnr != row.buf || !win_gotoid(row.win)
            Reply(id, 'changed')
            return
        endif
    elseif pickKind == 5
        normal! m'
        cursor(row.lnum, row.col)
    elseif &modified && (&autowrite || &autowriteall || index(['unload', 'delete', 'wipe'], &bufhidden) >= 0)
        Reply(id, 'modified')
        return
    elseif pickKind == 2 || pickKind == 6
        if row.buf > 0 && buflisted(row.buf)
            execute 'silent buffer ' .. row.buf
        elseif row.buf == 0 && pickKind == 6
            execute 'silent edit ' .. fnameescape(row.path)
        else
            Reply(id, 'changed')
            return
        endif
    elseif !empty(pickList) && Diagnostics(pickKind, {id: 0, changedtick: 0, size: 0}) ==# pickList
        execute (pickKind == 4 ? 'silent ll ' : 'silent cc ') .. row.index
    else
        Reply(id, 'changed')
        return
    endif
    NavigationState(0)
    Reply(id, 'moved')
enddef
)VIM";
} // namespace temper
