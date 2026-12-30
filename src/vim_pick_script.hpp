#pragma once

namespace temper {
// Snapshot and selection are separate messages. Only Vim interprets the
// handles. The picker never submits a command, pattern or diagnostic text.
inline constexpr char vim_pick_script[] = R"VIM(
var pickId = 0
var pickOrigin = 0
var pickKind = 0
var pickList: dict<any> = {}
var pickLocal: dict<any> = {}
var pickRows: list<dict<any>> = []

def PickName(buf: number): string
    return buf <= 0 || !bufexists(buf) || getbufvar(buf, '&buftype') !=# ''
        ? '' : fnamemodify(bufname(buf), ':p')
enddef

def Diagnostics(kind: number, fields: dict<any>): dict<any>
    return kind == 4 ? getloclist(0, fields) : getqflist(fields)
enddef

# Disk hunks only address this buffer if the saved bytes still agree.
# Avoid reading the file in Vim or sending its contents over the bridge.
def WorkingHash(): string
    var size = line2byte(line('$') + 1)
    if line('$') > 65537 || size < 0 || size > 4 * 1024 * 1024 + 2
            || index(['', 'utf-8'], &fileencoding) < 0 || !exists('*sha256')
        return ''
    endif
    var newline = &fileformat == 'dos' ? "\r\n" : &fileformat == 'mac' ? "\r" : "\n"
    var content = (&bomb ? "\ufeff" : '') .. join(getline(1, '$'), newline)
    if &endofline
        content ..= newline
    endif
    return sha256(content)
enddef

def Gather(kind: number): list<dict<any>>
    var candidates: list<dict<any>> = []
    if kind == 1 || kind == 4 || kind == 7
        for origin in (kind == 7 ? [1, 4] : [kind])
            var stamp = Diagnostics(origin, {id: 0, changedtick: 0, size: 0})
            if origin == 4
                pickLocal = stamp
            else
                pickList = stamp
            endif
            for i in range(min([stamp.size, 500]))
                var item = Diagnostics(origin, {items: 0, idx: i + 1}).items[0]
                if !item.valid || item.lnum < 1 || item.bufnr <= 0 || !empty(item.pattern)
                        || (kind == 7 && item.bufnr != bufnr())
                    continue
                endif
                var text = empty(item.type) ? item.text : item.type .. '  ' .. item.text
                if kind == 7 && empty(item.type)
                    text = '-  ' .. text
                endif
                if kind == 7 && origin == 4
                    text ..= '  ·  Location list'
                endif
                add(candidates, {buf: item.bufnr, index: i + 1, origin: origin, lnum: item.lnum,
                    col: max([1, item.col]), text: text})
            endfor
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
    elseif (kind == 8 || kind == 9) && !&modified
        add(candidates, {buf: bufnr(), lnum: line('.'), col: col('.'), text: kind == 9 ? WorkingHash() : ''})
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
    pickLocal = {}
    if (kind == 8 || kind == 9) && &modified
        Reply(id, 'modified')
        return
    endif
    var candidates = Gather(kind)
    var clipped = len(candidates) > 500 || get(pickList, 'size', 0) > 500 || get(pickLocal, 'size', 0) > 500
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

def StillListed(row: dict<any>): bool
    var origin = get(row, 'origin', 0)
    var stamp = origin == 4 ? pickLocal : pickList
    return !empty(stamp) && Diagnostics(origin, {id: 0, changedtick: 0, size: 0}) ==# stamp
enddef

# This read does not consume the list, switch a buffer or move the cursor.
def Peek(id: number, slot: number, token: number, snapshot: number, target: number)
    NavigationState(0)
    if navContext == '' || token != navToken || token != pickOrigin || snapshot != pickId
            || slot < 1 || slot > len(pickRows) || (pickKind != 7 && pickKind != 8 && pickKind != 9)
        Reply(id, 'changed')
        return
    endif
    var row = pickRows[slot - 1]
    if row.buf != bufnr() || b:changedtick != row.tick || PickName(row.buf) !=# row.path
            || target < 1 || target > line('$') || getftype(row.path) !=# 'file'
            || resolve(row.path) !=# row.path || !filereadable(row.path)
            || (pickKind >= 8 && &modified)
            || (pickKind == 7 && (!StillListed(row) || target != row.lnum))
        Reply(id, 'changed')
        return
    endif
    var first = max([1, target - 4])
    var last = min([line('$'), target + 4])
    var value = printf("V%d %d %d %d ", id, &modified ? 1 : 0, first, target)
    for n in range(first, last)
        if line2byte(n + 1) - line2byte(n) > 4097
            Reply(id, 'large')
            return
        endif
        var text = getline(n)
        if len(text) > 4096 || stridx(text, "\n") >= 0 || stridx(text, "\r") >= 0
            Reply(id, 'large')
            return
        endif
        value ..= printf("%d:%s", len(text), text)
    endfor
    ch_sendraw(wire, value .. "\n")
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
    elseif StillListed(row)
        execute (row.origin == 4 ? 'silent ll ' : 'silent cc ') .. row.index
    else
        Reply(id, 'changed')
        return
    endif
    NavigationState(0)
    Reply(id, 'moved')
enddef
)VIM";
} // namespace temper
