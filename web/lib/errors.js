// The patcher's error: `detail` is the message the command line prints for the problem, `code` names the problem
// for the page, which shows its own plain-language text for it (app.js).
export class IpaError extends Error {
  constructor(detail, code = "other") {
    super(detail);
    this.name = "IpaError";
    this.detail = detail;
    this.code = code;
  }
}

// Python's repr() of a str, as used in error messages
export function pyRepr(s) {
  const q = s.includes("'") && !s.includes('"') ? '"' : "'";
  let out = "";
  for (const ch of s) {
    const c = ch.codePointAt(0);
    if (ch === "\\") out += "\\\\";
    else if (ch === q) out += "\\" + q;
    else if (ch === "\n") out += "\\n";
    else if (ch === "\r") out += "\\r";
    else if (ch === "\t") out += "\\t";
    else if (c < 0x20 || c === 0x7f) out += "\\x" + c.toString(16).padStart(2, "0");
    else out += ch;
  }
  return q + out + q;
}
