/**

Lexes the GNU assembly the x86 and arm backends emit; see `docs/code.js` for the machinery.
The instruction is whatever starts a line, so one lexer serves both without a mnemonic list.

*/

class AsmCode extends Code {
    static WORDS = {
        decl: new Set([".align", ".ascii", ".bss", ".byte", ".comm", ".data", ".file", ".globl", ".ident", ".local",
                       ".long", ".p2align", ".quad", ".rodata", ".section", ".set", ".size", ".string", ".text", ".type",
                       ".weak", ".word", ".zero"]),
        register: new Set(["fp", "ip0", "ip1", "lr", "sp", "wsp", "xzr", "wzr"])
    }
    static CLASS = {...Code.CLASS, mnemonic: "token-keyword", register: "token-type", label: "token-special",
                    symbol: "token-special", modifier: "token-decl"}
    static TOKEN = /("(?:\\.|[^"\\])*")|('(?:\\.|[^'\\])*')|(\/\/.*)|(?<![\S])([A-Za-z_.$][\w.$]*:)|([@%][A-Za-z0-9_]+)|([xwvqdshb](?:[0-9]|[12][0-9]|3[01])(?![A-Za-z0-9_])(?:\.[0-9a-z]+)*(?:\[[^\]]*\])?)|([\$#][-+]?[\w.]+)|(:[a-z0-9]+:)|(0[xX][\da-fA-F]+|-?\d[\w.]*)|(\.[A-Za-z_][\w.]*)|([A-Za-z_][\w.]*)|(\s+|[^])/uy
    static KINDS = ["string", "string", "comment", "label", "register", "register", "literal", "modifier", "literal",
                    "word", "word", null]

    static kind(kind, text) {
        if (kind === "word" && /^\.L/.test(text)) return "symbol"
        if (kind === "register" && /^[@%](function|progbits)$/.test(text)) return "type"
        return super.kind(kind, text)
    }

    /// An operand never starts a line, so the first word on one is its instruction.
    static next(text, pos, state) {
        const token = super.next(text, pos, state)
        return token.kind === "name" && /(?:^|\n)[ \t]*$/.test(text.slice(0, pos)) ? {...token, kind: "mnemonic"} : token
    }
}

AsmCode.register("asm")
AsmCode.register("x86")
AsmCode.register("arm")
