import { afterEach, describe, expect, it, vi } from "vitest";
import faq from "../../../docs/FAQ.md?raw";

const { invokeMock, openExternalMock } = vi.hoisted(() => ({
  invokeMock: vi.fn(),
  openExternalMock: vi.fn(async () => {}),
}));

vi.mock("@tauri-apps/api/core", () => ({
  invoke: invokeMock,
}));

vi.mock("@tauri-apps/plugin-shell", () => ({
  open: openExternalMock,
}));

import { filterHelpTopics, helpAnswerAnchor, parseHelpTopics, renderHelpWindow } from "./window";

describe("Help topics", () => {
  it("gives every shipped question a unique anchor and resolves the cross-topic reference", () => {
    const topics = parseHelpTopics(faq);
    const anchors = topics.flatMap((topic) => topic.answers.map((answer) => helpAnswerAnchor(answer.question)));
    expect(new Set(anchors).size).toBe(anchors.length);
    expect(anchors.every(Boolean)).toBe(true);
    for (const [, fragment] of faq.matchAll(/\]\(#([\w-]+)\)/g)) expect(anchors).toContain(fragment);
  });
  it("keeps introductions and answers with their topic", () => {
    expect(parseHelpTopics("# FAQ\n\nContributor preamble.\n\n## Setup\n\nStart here.\n\n### Install?\n\nUse your ISO.\n\n## Support\n\nAsk the community.")).toEqual([
      { title: "Setup", introduction: "\nStart here.\n\n", answers: [{ question: "Install?", markdown: "\nUse your ISO.\n\n" }] },
      { title: "Support", introduction: "\nAsk the community.", answers: [] },
    ]);
  });

  it("retains every question and support link from the shipped FAQ", () => {
    const topics = parseHelpTopics(faq);
    expect(topics).toHaveLength(4);
    expect(topics.flatMap((topic) => topic.answers)).toHaveLength([...faq.matchAll(/^### /gm)].length);
    expect(topics.flatMap((topic) => topic.answers).every((answer) => answer.markdown.trim())).toBe(true);
    expect(topics[topics.length - 1].introduction).toContain("https://www.emaculation.com/forum");
    expect(topics[0].title).toBe("Installing and setting up a Mac");
  });

  it("searches questions and answer text across topics without changing the source", () => {
    const topics = parseHelpTopics(faq);
    const originalCount = topics.flatMap((topic) => topic.answers).length;
    const matches = filterHelpTopics(topics, "  TRANSLATED cache  ");
    expect(matches).toHaveLength(1);
    expect(matches[0].answers).toHaveLength(1);
    expect(matches[0].answers[0].question).toContain("translated-code cache");
    expect(filterHelpTopics(topics, "no-such-help-answer")).toEqual([]);
    expect(filterHelpTopics(topics, "   ")).toBe(topics);
    expect(topics.flatMap((topic) => topic.answers)).toHaveLength(originalCount);
    expect(filterHelpTopics(topics, "emaculation")[0].introduction).toContain("https://www.emaculation.com/forum");
  });

  it("documents same-PID Restart, Virtual Memory, System architecture, PRAM, and current Settings routes", () => {
    const topics = parseHelpTopics(faq);
    const allText = topics.flatMap((t) => [t.introduction, ...t.answers.map((a) => `${a.question}\n${a.markdown}`)]).join("\n");
    expect(allText).toContain("same running emulator process");
    expect(allText).not.toContain("briefly closes the Mac's window and relaunches");
    expect(allText).not.toContain("experimental Virtual Memory switch");
    expect(allText).not.toContain("Console toolbar or **Mac** menu");
    expect(allText).toContain("SheepStation → Settings…");
    expect(allText).not.toContain("SiliconSheep → Settings…");
    expect(allText).toContain("Host Runs…");
    expect(allText).toContain("Devices → Optical Drive → Software Library…");
    expect(allText).toContain("Follow Mac OS");
    expect(allText).toContain("128, 256, or 512 MB");
    expect(allText).toContain("64 MB");
    expect(allText).toContain("Coherent Memory");
    expect(allText).toContain("New Classic");
    expect(allText).toContain("Remember PRAM settings");
    expect(allText).toContain("Reset PRAM…");
  });

  it("documents VoiceOver and outSPOKEN 9.0 accessibility workflow notes", () => {
    const topics = parseHelpTopics(faq);
    expect(topics).toHaveLength(4);
    const allText = topics.flatMap((t) => [t.introduction, ...t.answers.map((a) => `${a.question}\n${a.markdown}`)]).join("\n");
    expect(allText).toContain("VoiceOver");
    expect(allText).toContain("outSPOKEN 9.0");
    expect(allText).toContain("SheepStation Machine.app");
    expect(allText).toContain("Cmd+Tab");
    expect(allText).toContain("Ctrl+F5");
    expect(allText).toContain("Opt+Cmd");
    expect(allText).toContain("Edward Mendelson");
    expect(allText).toContain("macos9osx.html");
    const matches = filterHelpTopics(topics, "VoiceOver outSPOKEN");
    expect(matches).toHaveLength(1);
    expect(matches[0].title).toBe("Running and managing Macs");
    expect(matches[0].answers.length).toBeGreaterThanOrEqual(1);
    expect(allText).toContain("What is UnClassic");
    expect(allText).toContain("Control+Click");
  });
});

interface HelpDomNode {
  tag: string;
  attrs: Map<string, string>;
  children: HelpDomNode[];
  parent: HelpDomNode | null;
  value: string;
  hidden: boolean;
  disabled: boolean;
  scrollTop: number;
  focused: boolean;
  dataset: Record<string, string>;
  getAttribute: (name: string) => string | null;
  setAttribute: (name: string, value: string) => void;
  hasAttribute: (name: string) => boolean;
  removeAttribute: (name: string) => void;
  addEventListener: (type: string, fn: (event: Record<string, unknown>) => void) => void;
  dispatch: (type: string, extra?: Record<string, unknown>) => void;
  focus: () => void;
  querySelectorAll: <T = HelpDomNode>(selector: string) => T[];
  querySelector: <T = HelpDomNode>(selector: string) => T | null;
  closest: <T = HelpDomNode>(selector: string) => T | null;
  innerHTML: string;
  textContent: string;
}

function buildHelpDom(html: string): HelpDomNode {
  const VOID_TAGS = new Set(["input", "br", "hr", "img", "meta", "link"]);
  const makeNode = (tag: string, attrs: Map<string, string>, parent: HelpDomNode | null): HelpDomNode => {
    const listeners = new Map<string, Array<(event: Record<string, unknown>) => void>>();
    const dataset: Record<string, string> = {};
    for (const [k, v] of attrs) {
      if (k.startsWith("data-")) {
        const camel = k.slice(5).replace(/-([a-z])/g, (_, c: string) => c.toUpperCase());
        dataset[camel] = v;
      }
    }
    let innerHtmlVal = "";
    let textVal = "";
    const node: HelpDomNode = {
      tag: tag.toLowerCase(),
      attrs,
      children: [],
      parent,
      value: attrs.get("value") ?? "",
      hidden: attrs.has("hidden"),
      disabled: attrs.has("disabled"),
      scrollTop: 0,
      focused: false,
      dataset,
      getAttribute: (name) => attrs.get(name) ?? null,
      setAttribute: (name, value) => {
        attrs.set(name, String(value));
      },
      hasAttribute: (name) => attrs.has(name),
      removeAttribute: (name) => {
        attrs.delete(name);
      },
      addEventListener: (type, fn) => {
        const list = listeners.get(type) ?? [];
        list.push(fn);
        listeners.set(type, list);
      },
      dispatch: (type, extra = {}) => {
        const event: Record<string, unknown> = {
          target: node,
          preventDefault: () => {
            event.defaultPrevented = true;
          },
          defaultPrevented: false,
          ...extra,
        };
        let cur: HelpDomNode | null = node;
        while (cur) {
          const curListeners = (cur as unknown as { _listeners: Map<string, Array<(e: Record<string, unknown>) => void>> })._listeners;
          for (const fn of curListeners.get(type) ?? []) fn(event);
          cur = cur.parent;
        }
      },
      focus: () => {
        node.focused = true;
      },
      querySelectorAll: <T = HelpDomNode>(selector: string) => collect(node, selector) as unknown as T[],
      querySelector: <T = HelpDomNode>(selector: string) => (collect(node, selector)[0] ?? null) as unknown as T | null,
      closest: <T = HelpDomNode>(selector: string) => {
        let cur: HelpDomNode | null = node;
        while (cur) {
          if (matches(cur, selector)) return cur as unknown as T;
          cur = cur.parent;
        }
        return null;
      },
      get innerHTML() {
        return innerHtmlVal;
      },
      set innerHTML(nextHtml: string) {
        innerHtmlVal = nextHtml;
        node.children = [];
        populateChildren(node, nextHtml);
      },
      get textContent() {
        return textVal;
      },
      set textContent(nextText: string) {
        textVal = nextText;
      },
    };
    (node as unknown as { _listeners: Map<string, Array<(e: Record<string, unknown>) => void>> })._listeners = listeners;
    return node;
  };

  function matches(node: HelpDomNode, selector: string): boolean {
    const s = selector.trim();
    if (s.startsWith("#")) return node.attrs.get("id") === s.slice(1);
    if (s.startsWith(".")) return (node.attrs.get("class") ?? "").split(/\s+/).includes(s.slice(1));
    const attrEq = s.match(/^\[([a-zA-Z0-9_-]+)="([^"]*)"\]$/);
    if (attrEq) return node.getAttribute(attrEq[1]) === attrEq[2];
    const attrPresent = s.match(/^\[([a-zA-Z0-9_-]+)\]$/);
    if (attrPresent) return node.hasAttribute(attrPresent[1]);
    return node.tag === s.toLowerCase();
  }

  function collect(root: HelpDomNode, selector: string): HelpDomNode[] {
    const out: HelpDomNode[] = [];
    const visit = (n: HelpDomNode) => {
      for (const child of n.children) {
        if (matches(child, selector)) out.push(child);
        visit(child);
      }
    };
    visit(root);
    return out;
  }

  function populateChildren(rootNode: HelpDomNode, fragment: string): void {
    const stack: HelpDomNode[] = [rootNode];
    const tokenRe = /<(\/?)([a-zA-Z0-9-]+)([^>]*)>|([^<]+)/g;
    let match: RegExpExecArray | null;
    while ((match = tokenRe.exec(fragment)) !== null) {
      if (match[4]) {
        stack[stack.length - 1].textContent += match[4];
        continue;
      }
      const [, closing, tag, rawAttrs] = match;
      const lower = tag.toLowerCase();
      if (closing) {
        for (let i = stack.length - 1; i >= 1; i--) {
          if (stack[i].tag === lower) {
            stack.length = i;
            break;
          }
        }
        continue;
      }
      const attrs = new Map<string, string>();
      const attrRe = /([a-zA-Z0-9_-]+)(?:="([^"]*)")?/g;
      let a: RegExpExecArray | null;
      while ((a = attrRe.exec(rawAttrs)) !== null) {
        attrs.set(a[1], a[2] ?? "");
      }
      const parent = stack[stack.length - 1];
      const el = makeNode(lower, attrs, parent);
      parent.children.push(el);
      if (!VOID_TAGS.has(lower) && !rawAttrs.trim().endsWith("/")) {
        stack.push(el);
      }
    }
  }

  const root = makeNode("div", new Map([["id", "app"]]), null);
  root.innerHTML = html;
  return root;
}

describe("Help window accessibility", () => {
  afterEach(() => {
    vi.unstubAllGlobals();
  });

  it("preserves a live search-status node outside reading.innerHTML and supports ArrowUp/ArrowDown/Home/End topic navigation", async () => {
    invokeMock.mockResolvedValue(faq);
    const appRoot = buildHelpDom("");

    vi.stubGlobal("document", {
      getElementById: (id: string) => (id === "app" ? appRoot : appRoot.querySelector(`#${id}`)),
      querySelectorAll: (sel: string) => appRoot.querySelectorAll(sel),
      querySelector: (sel: string) => appRoot.querySelector(sel),
      createElement: () => {
        let t = "";
        return {
          set textContent(v: string) { t = v; },
          get innerHTML() {
            return t.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;").replaceAll('"', "&quot;");
          },
        };
      },
    });

    await renderHelpWindow();

    const reading = appRoot.querySelector("#help-reading")!;
    const statusEl = appRoot.querySelector("#help-search-status")!;
    expect(statusEl).not.toBeNull();
    expect(statusEl.getAttribute("role")).toBe("status");
    expect(statusEl.getAttribute("aria-live")).toBe("polite");
    // Status element must live outside #help-reading so reading.innerHTML replacement never destroys it.
    expect(reading.querySelector("#help-search-status")).toBeNull();

    const searchInput = appRoot.querySelector("#help-search")!;
    searchInput.value = "translated";
    searchInput.dispatch("input");

    // Live region node reference must remain identical across search updates.
    expect(appRoot.querySelector("#help-search-status")).toBe(statusEl);
    expect(statusEl.textContent).toContain("Matches in 1 topic");
    expect(reading.innerHTML).not.toContain('role="status"');

    searchInput.value = "no-such-help-answer";
    searchInput.dispatch("input");
    expect(appRoot.querySelector("#help-search-status")).toBe(statusEl);
    expect(statusEl.textContent).toContain("No results");
    // #help-reading itself also keeps visible empty-state text for tour.spec.ts.
    expect(reading.innerHTML).toContain("No results");

    const clearBtn = appRoot.querySelector(".help-search__clear")!;
    clearBtn.dispatch("click");
    expect(statusEl.textContent).toBe("");

    // Topic keyboard navigation across the 4 topics.
    const topics = appRoot.querySelectorAll(".help-topic");
    expect(topics).toHaveLength(4);
    expect(topics[0].getAttribute("aria-current")).toBe("page");

    topics[0].dispatch("keydown", { key: "ArrowDown" });
    expect(topics[0].getAttribute("aria-current")).toBeNull();
    expect(topics[1].getAttribute("aria-current")).toBe("page");
    expect(topics[1].focused).toBe(true);
    expect(reading.innerHTML).toContain("Running and managing Macs");

    topics[1].dispatch("keydown", { key: "End" });
    expect(topics[3].getAttribute("aria-current")).toBe("page");
    expect(topics[3].focused).toBe(true);

    topics[3].dispatch("keydown", { key: "ArrowDown" });
    expect(topics[0].getAttribute("aria-current")).toBe("page");
    expect(topics[0].focused).toBe(true);

    topics[0].dispatch("keydown", { key: "ArrowUp" });
    expect(topics[3].getAttribute("aria-current")).toBe("page");
    expect(topics[3].focused).toBe(true);

    topics[3].dispatch("keydown", { key: "Home" });
    expect(topics[0].getAttribute("aria-current")).toBe("page");
    expect(topics[0].focused).toBe(true);
  });
});
