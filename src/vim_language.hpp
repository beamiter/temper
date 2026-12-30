#pragma once

namespace temper {
// Appended to the single-use Vim9 script. The channel accepts fixed action
// numbers, positions, files, search results or one identifier, never arbitrary Ex or key input.
inline constexpr char vim_navigation[] = R"VIM(
const providers = ['LspGotoDefinition', 'LspHover', 'LspShowReferences', 'LspFormat', 'LspRename']
var inspected = ''
var ticket = 0
var lastRequest = 0
var navContext = ''
var navToken = 0
var navHeartbeat = reltime()
var searchList: dict<any> = {}

def Identifier(word: string): bool
    return len(word) <= 128 && word =~# '^[A-Za-z_][A-Za-z0-9_]*$'
enddef

def Reply(id: number, status: string, caps = '00000', word = '-')
    ch_sendraw(wire, printf("T%d %s %s %s\n", id, status, caps, word))
enddef

def NormalView(): bool
    return mode(1) ==# 'n' && state('moaxwS') == ''
        && &encoding == 'utf-8' && !HasPopup()
enddef

# Include a short-lived position even when VTE is drawing a complex buffer.
# The heartbeat contains no source text or file names.
def NavigationState(timer: number)
    if ch_status(wire) != 'open'
        timer_stop(timer)
        return
    endif
    var supported = &buftype == '' || &buftype == 'quickfix' || &filetype == 'netrw'
    var context = supported && NormalView()
        ? string([win_getid(), bufnr(), b:changedtick, line('.'), col('.'), &buftype, expand('%:p')]) : ''
    if context !=# navContext
        navContext = context
        navToken += 1
    elseif timer != 0 && reltimefloat(reltime(navHeartbeat)) < 0.15
        return
    endif
    navHeartbeat = reltime()
    ch_sendraw(wire, empty(context) ? "N0 0 0\n" : printf("N%d %d %d\n", navToken, line('.'), col('.')))
enddef

# Adjust the index only for the unchanged list created by our last search.
# Manual :colder, :cexpr or plugin updates must keep their own position.
def SelectSearchHit()
    if empty(searchList) || getqflist({id: 0, changedtick: 0}) !=# searchList
        return
    endif
    var entries = getqflist()
    for i in range(len(entries))
        var item = entries[i]
        if item.bufnr == bufnr() && item.lnum == line('.') && item.col == col('.')
            if setqflist([], 'a', {id: searchList.id, idx: i + 1}) == 0
                searchList = getqflist({id: 0, changedtick: 0})
            endif
            return
        endif
    endfor
enddef

def Navigate(id: number, kind: number, token: number, location: string, path: string)
    NavigationState(0)
    if navContext == '' || token != navToken
        Reply(id, 'changed')
        return
    endif
    if &buftype != '' && !(&filetype == 'netrw' && kind == 12)
            && !(&buftype == 'quickfix' && index([3, 4, 13], kind) >= 0)
        Reply(id, 'busy')
        return
    endif
    if kind == 7
        silent write
    elseif kind == 8
        silent wall
    elseif kind == 9
        if &modified
            Reply(id, 'modified')
            return
        endif
        bdelete
    elseif kind == 10
        vsplit
    elseif kind == 11
        split
    elseif kind == 12
        execute 'Lexplore'
    elseif kind == 13
        copen
    elseif (kind != 0 || !empty(path)) && &modified
            && (&autowrite || &autowriteall || index(['unload', 'delete', 'wipe'], &bufhidden) >= 0)
        Reply(id, 'modified')
        return
    elseif kind == 0
        var position = split(location, ':')
        var lnum = str2nr(position[0])
        var column = str2nr(position[1])
        if max([lnum, column]) > 2147483647 || (min([lnum, column]) < 1
                && (empty(path) || lnum != 0 || column != 0))
            Reply(id, 'invalid')
            return
        endif
        var here = empty(path) || expand('%:p') ==# path
        if !here
            if path[0] != '/' || len(path) > 4095 || path =~# '[[:cntrl:]]'
                    || getftype(path) != 'file' || !filereadable(path)
                Reply(id, 'invalid')
                return
            endif
            execute 'silent edit ' .. fnameescape(path)
        endif
        if lnum > 0 && (lnum != line('.') || column != col('.'))
            if here
                normal! m'
            endif
            cursor(lnum, column)
        endif
        if !empty(path) && lnum == line('.') && column == col('.')
            SelectSearchHit()
        endif
    elseif kind == 1 || kind == 2
        var [jumps, jumpIndex] = getjumplist()
        var available = false
        for i in range(len(jumps))
            var entry = jumps[i]
            if (kind == 1 ? i < jumpIndex : i > jumpIndex) && get(entry, 'lnum', 0) > 0
                    && (get(entry, 'bufnr', 0) != bufnr() || entry.lnum != line('.') || entry.col != col('.') - 1)
                available = true
                break
            endif
        endfor
        if !available
            Reply(id, 'end')
            return
        endif
        # The explicit count keeps :normal from trimming CTRL-I as a tab.
        execute kind == 1 ? "normal! 1\<C-O>" : "normal! 1\<C-I>"
    elseif kind == 3
        cnext
    elseif kind == 4
        cprevious
    elseif kind == 5
        bprevious
    elseif kind == 6
        bnext
    endif
    NavigationState(0)
    Reply(id, 'moved')
enddef

# Validate the complete batch before creating one new list. No search text
# is interpreted as a command, and the previous list remains in :colder.
def PublishSearch(id: number, token: number, deadline: number, payload: string, build: bool)
    NavigationState(0)
    if navContext == '' || token != navToken
        Reply(id, 'changed')
        return
    endif
    var separators = count(payload, "\t")
    if len(payload) > 600 * 1024 || separators > 1999 || separators % 4 != 3
        Reply(id, 'invalid')
        return
    endif
    var fields = split(payload, "\t", true)
    var entries: list<dict<any>> = []
    for offset in range(0, len(fields) - 1, 4)
        var path = fields[offset]
        var snippet = fields[offset + 3]
        if path[0] != '/' || len(path) > 4095 || path =~# '/\.\./' || path =~# '[[:cntrl:]]'
                || len(snippet) > 256 || snippet =~# '[[:cntrl:]]' || fields[offset + 1] !~# '^[1-9][0-9]\{0,9}$'
                || fields[offset + 2] !~# '^[1-9][0-9]\{0,9}$'
                || getftype(path) != 'file' || !filereadable(path)
            Reply(id, 'invalid')
            return
        endif
        var lnum = str2nr(fields[offset + 1])
        var column = str2nr(fields[offset + 2])
        if lnum > 2147483647 || column > 2147483647
            Reply(id, 'invalid')
            return
        endif
        add(entries, {filename: path, lnum: lnum, col: column, text: snippet})
    endfor
    if localtime() > deadline
        Reply(id, 'busy')
        return
    endif
    var title = build ? 'Temper build' : 'Temper project search'
    var status = setqflist([], ' ', {title: title, items: entries})
    if status == 0
        searchList = getqflist({id: 0, changedtick: 0})
    endif
    Reply(id, status == 0 ? 'moved' : 'error')
enddef

# A tag address can be just a line number. Vim9's def syntax requires a
# leading colon for ranges, so let Vim use its normal tag command parser.
func JumpTag(word)
    execute 'tag ' .. a:word
endfunc

)VIM";

inline constexpr char vim_language[] = R"VIM(
def Language(ch: channel, msg: string)
    var header = 0
    if msg[0] ==# 'Q'
        header = matchend(msg, '^Q[0-9]\{1,10} [01] [0-9]\{1,10} [0-9]\{1,10} ')
        if header < 1 || len(msg) > 600 * 1024 + 64
            return
        endif
    elseif msg[0] ==# 'V'
        if len(msg) > 72 || msg !~# '^V[0-9]\{1,10} [1-9][0-9]\{0,2} [0-9]\{1,10} [0-9]\{1,10} [1-9][0-9]\{0,9} [1-9][0-9]\{0,9}$'
            return
        endif
    elseif msg[0] ==# 'P' || msg[0] ==# 'J'
        if len(msg) > 72 || (msg !~# '^P[0-9]\{1,10} [1-9] [0-9]\{1,10} [0-9]\{1,10} -$'
                && msg !~# '^J[0-9]\{1,10} [0-9]\{1,3} [0-9]\{1,10} [0-9]\{1,10} [1-9][0-9]\{0,9}$')
            return
        endif
    elseif msg[0] ==# 'F'
        if len(msg) > 4250 || msg !~# '^F[0-9]\+ 0 [0-9]\+ [0-9]\+ [0-9]\{1,10}:[0-9]\{1,10} /'
            return
        endif
    elseif len(msg) > 224 || (msg !~# '^T[0-9]\+ [0-5] [0-9]\+ [0-9]\+ [A-Za-z0-9_-]\+$'
            && msg !~# '^N[0-9]\+ \%([0-9]\|1[0-3]\) [0-9]\+ [0-9]\+ [0-9]\{1,10}:[0-9]\{1,10}$')
        return
    endif
    var parts = header > 0 ? split(strpart(msg, 0, header)) : split(msg, ' ', true)
    var id = str2nr(parts[0][1 :])
    if id <= lastRequest
        return
    endif
    lastRequest = id
    var kind = str2nr(parts[1])
    var prior = ticket
    ticket = 0
    try
        if localtime() > str2nr(parts[3]) || !NormalView() || (msg[0] ==# 'T' && &buftype != '')
            Reply(id, 'busy')
            return
        endif
        if msg[0] ==# 'Q'
            PublishSearch(id, str2nr(parts[2]), str2nr(parts[3]), strpart(msg, header), kind == 1)
            return
        endif
        if msg[0] ==# 'P'
            ListChoices(id, kind, str2nr(parts[2]))
            return
        endif
        if msg[0] ==# 'V'
            Peek(id, kind, str2nr(parts[2]), str2nr(parts[4]), str2nr(parts[5]))
            return
        endif
        if msg[0] ==# 'J'
            try
                Choose(id, kind, str2nr(parts[2]), str2nr(parts[4]))
            catch /E\%(37\|162\):/
                Reply(id, 'modified')
            endtry
            return
        endif
        if msg[0] ==# 'N' || msg[0] ==# 'F'
            try
                Navigate(id, kind, str2nr(parts[2]), parts[4], join(parts[5 :], ' '))
            catch /E\%(42\|553\):/
                Reply(id, 'end')
            catch /E\%(37\|162\):/
                Reply(id, 'modified')
            endtry
            return
        endif
        var word = '-'
        if getline('.')[col('.') - 1] =~# '\k'
            var candidate = expand('<cword>')
            if Identifier(candidate)
                word = candidate
            endif
        endif
        var writable = &modifiable && !&readonly && &undolevels >= 0
        var caps = ''
        for i in range(5)
            if (i >= 3 && !writable) || (i == 4 && word == '-')
                caps ..= '0'
            elseif exists(':' .. providers[i]) == 2
                caps ..= '1'
            elseif i == 0 && word != '-' && !empty(tagfiles())
                caps ..= '2'
            else
                caps ..= '0'
            endif
        endfor
        var context = string([win_getid(), bufnr(), b:changedtick, line('.'), col('.'),
            expand('%:p'), &filetype, caps, word])
        if kind == 0
            inspected = context
            ticket = id
            Reply(id, 'ready', caps, word)
            return
        endif
        if prior == 0 || prior != str2nr(parts[2]) || inspected !=# context
            Reply(id, 'changed')
            return
        endif
        if caps[kind - 1] == '0' || (kind == 5 && (!Identifier(parts[4]) || parts[4] ==# word))
            Reply(id, 'invalid')
            return
        endif
        if kind == 1 && caps[0] == '2'
            JumpTag(word)
            Reply(id, 'tag')
            return
        endif
        if kind >= 4
            # Start a separate undo block without changing either option.
            &g:undolevels = &g:undolevels
        endif
        execute providers[kind - 1] .. (kind == 5 ? ' ' .. parts[4] : '')
        # Providers can finish asynchronously. Dispatch is all we can attest.
        Reply(id, 'sent')
    catch /E426:/
        Reply(id, 'missing')
    catch
        Reply(id, 'error')
        echomsg v:exception
    endtry
enddef

if ch_status(wire) == 'open'
    ch_setoptions(wire, {mode: 'nl', callback: Language})
    timer_start(40, NavigationState, {repeat: -1})
endif
)VIM";
} // namespace temper
