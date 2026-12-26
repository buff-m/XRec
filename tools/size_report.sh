#!/usr/bin/env bash
# 统计 MSVC 链接映射文件（/MAP）里各个库占用的大小，回答「exe 的体积都花在了谁身上」。
#
# 这个脚本只读映射文件里「Publics by Value」那一份表（文件末尾还有一份「Static symbols」，没有读），所以大小是估算的：
#   - 普通符号 = 同一节内下一个符号的地址与它之差（紧跟其后的静态代码会算到它头上）
#   - 链接器的跳板 = 每条固定 6 字节（增量链接留下的小桩：一条 jmp 指令，转到本程序自己的函数，或者转到系统 DLL 的导入项）
#   - 没被公开符号带住的静态函数统计不到。程序自己的代码大多写在匿名名字空间里，所以「程序自身」的代码偏小
#     （写这段注释时：这里报 82 KB，把静态符号也算上是 107 KB）。要对账就看 exe 里各个节实际的大小
# 节内排在最后的符号不计入。结果足以看出体积的大头，不适合做精确对账。
# 「数据」一列包含只读数据节里的静态表、字符串和 x64 的函数展开信息表。
# 落在 .bss 这类未初始化的小节里的符号单列成「未初始化」：它们不占文件体积（零初始化的静态缓冲区），
# 不计入合计。
#
# 用法：
#   cmake -S . -B build/out -DXREC_MAP=ON && cmake --build build/out --config Release
#   tools/size_report.sh build/out/Release/XRec.map
set -euo pipefail
map="${1:?用法: size_report.sh <XRec.map>}"

awk '
    BEGIN { OFS = "\t" }
    # 节表（在符号表前面）：形如  0003:00000160 00045ca0H .bss  DATA，记下每个小节在它那一节里的起点
    /^ [0-9a-f]+:[0-9a-f]{8} [0-9a-f]{8}H +\./ {
        split($1, at, ":")
        subCount[at[1]]++
        subStart[at[1], subCount[at[1]]] = strtonum("0x" at[2])
        subName[at[1], subCount[at[1]]] = $3
        next
    }
    /Publics by Value/ { inside = 1; next }
    inside && /entry point at/ { inside = 0 }
    !inside { next }
    # 形如： 0001:0001deb4  av_match_list  000000014001eb4  f  libavutil:avstring.o
    $1 !~ /^[0-9a-f]+:[0-9a-f]+$/ { next }
    {
        split($1, at, ":")
        if (at[1] == "0000") next  # 绝对符号，不占文件空间
        part = (at[1] == "0001") ? "代码" : "数据"
        # 循环变量不用 i（原因见下面「导入表」那条判断上面的注释）
        rva = strtonum("0x" at[2])
        last = 0
        for (k = 1; k <= subCount[at[1]] && subStart[at[1], k] <= rva; ++k) last = k
        if (last && subName[at[1], last] ~ /^\.bss/) part = "未初始化"
        owner = $NF
        thunk = 0
        if ($(NF - 1) == "i") {
            thunk = 1
            owner = "链接器的跳板（增量链接留下的小桩，每条 6 字节）"
        } else if (owner ~ /^libav|^libsw/) {
            sub(/:.*/, "", owner)
            owner = "ffmpeg " owner
        } else if (owner ~ /^LIBCMT|^libucrt|^libvcruntime|^MSVCRT|^OLDNAMES/) {
            owner = "C 运行库"
        } else if (owner ~ /\.obj$/) {
            owner = "程序自身"
        # 「库名:xxx.dll」是导入表里的符号。awk 的正则后面不能写 /i（没有「忽略大小写」这种写法）：以前这里
        # 写的是 /\.dll$/i，实际的意思是「这一行自己以 .dll 结尾」（得 1）拼上变量 i（没定义过，是空串），
        # 再把 "1" 当正则去匹配 owner——只有名字里带 1 的 d2d1:d2d1.dll 被认了出来。映射文件里的扩展名都是小写
        } else if (owner ~ /^[A-Za-z0-9_]+:[A-Za-z0-9_.-]+$/ && owner ~ /\.dll$/) {
            owner = "导入表（" owner "）"
        }
        print at[1], strtonum("0x" at[2]), part, owner, thunk
    }
' "$map" | sort -t "$(printf '\t')" -k1,1 -k2,2n | awk '
    BEGIN { FS = "\t" }
    # 同一节内相邻两个符号的地址差，就是前一个符号的大小；跳板则固定 6 字节
    NR > 1 && $1 == section { size[prevPart "  " prevOwner] += (prevThunk ? 6 : $2 - prevRva) }
    { section = $1; prevRva = $2; prevPart = $3; prevOwner = $4; prevThunk = $5 }
    END { for (key in size) printf "%10d\t%s\n", size[key], key }
' | sort -t "$(printf '\t')" -k1,1nr | awk '
    BEGIN { FS = "\t"; printf "%12s  %s\n", "字节", "归属" }
    { printf "%12d  %s\n", $1, $2 }
    $2 !~ /^未初始化/ { total += $1 }
    END { printf "%12d  %s\n", total, "合计（估算，不含未初始化的）" }
'
