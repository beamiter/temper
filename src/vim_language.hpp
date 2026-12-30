#pragma once

namespace temper {
// Appended to the single-use Vim9 script. The channel accepts fixed action
// numbers and one restricted identifier, never arbitrary Ex or key input.
inline constexpr char vim_language[] = R"VIM(
const providers = ['LspGotoDefinition', 'LspHover', 'LspShowReferences', 'LspFormat', 'LspRename']
var inspected = ''
var ticket = 0
var lastRequest = 0

def Identifier(word: string): bool
    return len(word) <= 128 && word =~# '^[A-Za-z_][A-Za-z0-9_]*$'
enddef

def Reply(id: number, status: string, caps = '00000', word = '-')
    ch_sendraw(wire, printf("T%d %s %s %s\n", id, status, caps, word))
enddef

# A tag address can be just a line number. Vim9's def syntax requires a
# leading colon for ranges, so let Vim use its normal tag command parser.
func JumpTag(word)
    execute 'tag ' .. a:word
endfunc

def Language(ch: channel, msg: string)
    if len(msg) > 224 || msg !~# '^T[0-9]\+ [0-5] [0-9]\+ [0-9]\+ [A-Za-z0-9_-]\+$'
        return
    endif
    var parts = split(msg)
    var id = str2nr(parts[0][1 :])
    if id <= lastRequest
        return
    endif
    lastRequest = id
    var kind = str2nr(parts[1])
    var prior = ticket
    ticket = 0
    try
        if localtime() > str2nr(parts[3]) || mode(1) !=# 'n' || state('moaxwS') != ''
                || &buftype != '' || &encoding != 'utf-8' || HasPopup()
            Reply(id, 'busy')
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
endif
)VIM";
} // namespace temper
