// Collapsible JSON-like tree viewer. Renders any JS value; Uint8Array shows as
// hex. Used for the decoded protobuf envelope now, and the Meshtastic Data
// message once decrypt+decode lands.

import { el, when, state } from "@nemanjan00/qrp";

const isBytes = (v) => v instanceof Uint8Array;
const hexOf = (u8) =>
  Array.from(u8, (b) => b.toString(16).toUpperCase().padStart(2, "0")).join(" ");

export function jsonTree(value) {
  return node(value);
}

function node(value) {
  if (isBytes(value)) return el("span", { class: "j-bytes" }, hexOf(value) || "∅");
  if (value === null || value === undefined)
    return el("span", { class: "j-null" }, String(value));
  const t = typeof value;
  if (t === "number" || t === "boolean")
    return el("span", { class: "j-num" }, String(value));
  if (t === "string") return el("span", { class: "j-str" }, JSON.stringify(value));
  if (Array.isArray(value)) return collapsible(value.map((v, i) => [i, v]), "[", "]");
  if (t === "object") return collapsible(Object.entries(value), "{", "}");
  return el("span", {}, String(value));
}

function collapsible(entries, open, close) {
  const ui = state({ open: true });
  return el("div", { class: "j-node" }, [
    el(
      "span",
      { class: "j-toggle", onclick: () => (ui.open = !ui.open) },
      () => (ui.open ? "▾" : "▸") + " " + open
    ),
    when(
      () => ui.open,
      () =>
        el(
          "div",
          { class: "j-children" },
          entries.map(([k, v]) =>
            el("div", { class: "j-row" }, [
              el("span", { class: "j-key" }, k + ": "),
              node(v),
            ])
          )
        ),
      () => el("span", { class: "j-fold" }, " … ")
    ),
    el("span", { class: "j-brace" }, close),
  ]);
}
