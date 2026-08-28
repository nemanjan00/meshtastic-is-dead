// Searchable node-db picker (typeahead combobox) for the attack tools.
//
// A raw hex node id is impossible to pick from memory, and a flat <select> is
// unusable once the mesh has more than a handful of nodes. This is a filter-as-
// you-type box: it matches the live node registry by name OR hex id, shows the
// hits in a dropdown, and writes the chosen "!xxxxxxxx" id into a bound state
// field. It subscribes to nodesMeta.rev so the list fills in as NodeInfo frames
// arrive, and it degrades to a plain hint when the node db is still empty.
//
// Usage: nodePicker(tk, "target", { label: "victim from node db" })
//   -> reads/writes tk.target as a hex string ("!1a2b3c4d").

import { state, el } from "@nemanjan00/qrp";
import { nodes, nodesMeta, nodeChan } from "../app.js"; // shared registry (import cycle is safe — used at render time)

const idHex = (id) => "!" + (id >>> 0).toString(16).padStart(8, "0");
const MAX_HITS = 60; // cap the dropdown so a big mesh can't render thousands of rows

export function nodePicker(target, key, opts = {}) {
  const label = opts.label || "node from db";
  // Match the ambient form styling: attack tools use blast-row/blast-in, the
  // settings tabs (position/impersonate) use keyrow/keyin. Defaults suit the
  // attack tools.
  const rowClass = opts.rowClass || "blast-row";
  const inputClass = opts.inputClass || "blast-in";
  const box = state({ q: "", open: false, picked: false });

  // Filter the registry by the query — matches short name, long name, or hex id
  // (with or without the leading '!'). Empty query lists everything (capped).
  function hits() {
    nodesMeta.rev; // subscribe: enumeration isn't per-key tracked in qrp
    // After a pick, box.q holds the chosen label — don't filter by it; show the
    // full list so the next focus is a fresh browse. Typing clears `picked`.
    const q = box.picked ? "" : box.q.trim().toLowerCase().replace(/^!/, "");
    const out = [];
    for (const [id, n] of Object.entries(nodes)) {
      const hex = idHex(id);
      const short = n.short || "";
      const long = n.long || "";
      if (
        !q ||
        short.toLowerCase().includes(q) ||
        long.toLowerCase().includes(q) ||
        hex.slice(1).includes(q)
      ) {
        const name = short || long || "(unnamed)";
        out.push({
          hex,
          pick: `${name}  ${hex}`, // concise value shown in the box once chosen
          text: `${name}  ${hex}` + (long && long !== short ? `  ${long}` : ""), // dropdown row
        });
        if (out.length >= MAX_HITS) break;
      }
    }
    return out;
  }

  function pick(h) {
    target[key] = h.hex; // write the id into the tool's bound field
    box.q = h.pick;
    box.picked = true;
    box.open = false;
    // Prefill the channel (and key, if we've ever decrypted this node) it talks
    // on, so the attack lands on the right channel without a second lookup.
    const info = nodeChan[parseInt(h.hex.slice(1), 16) >>> 0];
    if (info) {
      if (opts.chanField && info.channel != null) target[opts.chanField] = info.channel;
      if (opts.keyField && info.key) target[opts.keyField] = info.key;
    }
    // Escape hatch for callers whose channel/key aren't plain numeric fields
    // (e.g. a "0x08" hex-string channel) — they format it themselves.
    if (opts.onPick) opts.onPick(h.hex, info);
  }

  // NB: the reactive dropdown is a DIRECT child arg, not an element of a child
  // array — qrp only treats a top-level function child as reactive; a function
  // inside a child array is flattened and stringified (renders as source text).
  return el(
    "div",
    { class: "nodepick" },
    el("div", { class: rowClass }, [
      el("span", { class: "keylbl" }, label),
      el("input", {
        class: inputClass,
        placeholder: "type a name or !id…",
        spellcheck: "false",
        bind: [box, "q"],
        // Select-all on focus so re-picking is one keystroke, not a manual clear
        // of the previous label.
        onfocus: (e) => { box.open = true; e.target.select(); },
        oninput: () => { box.open = true; box.picked = false; },
        // Delay the close so a click on a result registers before the list is
        // torn down (the classic combobox blur-vs-click race).
        onblur: () => setTimeout(() => (box.open = false), 150),
      }),
    ]),
    () => {
      if (!box.open) return el("span", {});
      if (!Object.keys(nodes).length)
        return el("div", { class: "nodepick-empty dim" }, "node db empty — nodes appear as NodeInfo is heard");
      const list = hits();
      if (!list.length) return el("div", { class: "nodepick-empty dim" }, "no match");
      return el(
        "div",
        { class: "nodepick-list" },
        list.map((h) => el("div", { class: "nodepick-item", onclick: () => pick(h) }, h.text)),
      );
    },
  );
}
