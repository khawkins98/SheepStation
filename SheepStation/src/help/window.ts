import { invoke } from "@tauri-apps/api/core";
import { open as openExternal } from "@tauri-apps/plugin-shell";
import { errorMessage } from "../shared/command-error.ts";
import { escapeAttr, renderMiniMarkdown, stripDocumentPreamble } from "../shared/escape.ts";
import { showToast } from "../shared/toast.ts";
import { PROJECT_ISSUES_URL } from "../shared/project-links.ts";

export function helpAnswerAnchor(question: string): string {
  return question.toLowerCase().replace(/[^\w\s-]/g, "").trim().replace(/\s+/g, "-");
}

interface HelpTopic {
  title: string;
  introduction: string;
  answers: { question: string; markdown: string }[];
}

export function filterHelpTopics(topics: HelpTopic[], query: string): HelpTopic[] {
  const words = query.trim().toLowerCase().split(/\s+/).filter(Boolean);
  if (!words.length) return topics;
  const matches = (text: string) => words.every((word) => text.toLowerCase().includes(word));
  return topics.map((topic) => {
    const wholeTopic = matches(topic.title);
    return {
      ...topic,
      introduction: wholeTopic || matches(topic.introduction) ? topic.introduction : "",
      answers: wholeTopic ? topic.answers : topic.answers.filter((answer) => matches(`${answer.question} ${answer.markdown}`)),
    };
  }).filter((topic) => topic.introduction.trim() || topic.answers.length);
}

// The repository FAQ remains the content source. Split only its existing H2/H3
// structure so editing an answer does not require maintaining a second UI copy.
export function parseHelpTopics(markdown: string): HelpTopic[] {
  return stripDocumentPreamble(markdown).trim().split(/(?=^## )/m).filter(Boolean).map((section) => {
    const [heading, ...lines] = section.split("\n");
    const parts = lines.join("\n").split(/(?=^### )/m);
    const introduction = parts[0].startsWith("### ") ? "" : parts.shift() || "";
    return {
      title: heading.replace(/^## /, ""),
      introduction,
      answers: parts.filter((part) => part.trim()).map((part) => {
        const [question, ...body] = part.split("\n");
        return { question: question.replace(/^### /, ""), markdown: body.join("\n") };
      }),
    };
  });
}

export const OPEN_SHEEP_APPS_EVENT = "open-sheep-apps";

export async function renderHelpWindow(openSheepApps?: () => Promise<boolean>): Promise<void> {
  const app = document.getElementById("app")!;
  // Keep #help-search-status outside #help-reading so replacing reading.innerHTML
  // updates the live region's textContent without destroying the node VoiceOver tracks.
  // Design reference: utmapp/UTM (VMWizardView.swift, Apache-2.0) and
  // insidegui/VirtualBuddy (VirtualBuddyGuest/GuestAppDelegate.swift, BSD-2-Clause),
  // with original TypeScript implementation in SheepStation.
  app.innerHTML = `<main class="help-window" aria-labelledby="help-heading">
    <header class="help-window__header">
      <div><h1 id="help-heading">Help</h1>
      <p>Set up and get more from your classic Mac.</p></div>
      <div class="help-search">
        <label class="ss-sr-only" for="help-search">Search Help</label>
        <input class="input" id="help-search" type="search" placeholder="Search Help" aria-controls="help-reading" disabled />
        <button class="btn btn-quiet help-search__clear" type="button" hidden>Clear</button>
      </div>
    </header>
    <div class="help-window__workspace">
      <nav class="help-topics" aria-label="Help topics"><h2>Topics</h2><div id="help-topic-list"></div></nav>
      <div class="help-reading-pane">
        <p id="help-search-status" class="help-search__status" role="status" aria-live="polite"></p>
        <section id="help-reading" class="help-reading faq-panel__body" tabindex="0" aria-labelledby="help-topic-heading">
          <h2 id="help-topic-heading">Loading help…</h2>
        </section>
      </div>
    </div>
  </main>`;
  const reading = app.querySelector<HTMLElement>(".help-reading")!;
  const searchStatus = app.querySelector<HTMLElement>("#help-search-status")!;
  const navigation = app.querySelector<HTMLElement>("#help-topic-list")!;
  const search = app.querySelector<HTMLInputElement>("#help-search")!;
  const clear = app.querySelector<HTMLButtonElement>(".help-search__clear")!;
  // Also covers the recovery link if loading the FAQ fails. A target="_blank"
  // anchor alone does not provide the desktop app's external-browser dispatch.
  reading.addEventListener("click", (event) => {
    const link = (event.target as HTMLElement).closest<HTMLAnchorElement>("a[href]");
    const href = link?.getAttribute("href") || "";
    if (!/^https?:\/\//i.test(href)) return;
    event.preventDefault();
    void openExternal(href).catch((err) => showToast(`Could not open this link: ${String(err)}`, "error"));
  });
  try {
    const topics = parseHelpTopics(await invoke<string>("get_faq"));
    if (!topics.length) throw new Error("No help topics were found.");
    navigation.innerHTML = topics.map((topic, index) => `<button type="button" class="help-topic" data-help-topic="${index}">
      <span>${escapeAttr(topic.title)}</span>${topic.answers.length ? `<small>${topic.answers.length}</small>` : ""}
    </button>`).join("");
    const topicBody = (topic: HelpTopic, expandAll = false) => `
      ${topic.introduction.trim() ? `<div class="help-introduction">${renderMiniMarkdown(topic.introduction)}</div>` : ""}
      <div class="help-answers">${topic.answers.map((answer, i) => `<details class="help-answer" id="${escapeAttr(helpAnswerAnchor(answer.question))}"${expandAll || i === 0 ? " open" : ""}>
        <summary>${escapeAttr(answer.question)}</summary>
        <div class="help-answer__body">${renderMiniMarkdown(answer.markdown)}</div>
      </details>`).join("")}</div>`;
    let selectedTopic = 0;
    const selectTopic = (index: number, moveFocus = false) => {
      selectedTopic = index;
      search.value = "";
      clear.hidden = true;
      searchStatus.textContent = "";
      const topic = topics[index];
      const topicButtons = [...navigation.querySelectorAll<HTMLElement>(".help-topic")];
      topicButtons.forEach((button, i) => {
        if (i === index) button.setAttribute("aria-current", "page");
        else button.removeAttribute("aria-current");
      });
      if (moveFocus) topicButtons[index]?.focus();
      reading.innerHTML = `<h2 id="help-topic-heading">${escapeAttr(topic.title)}</h2>${topicBody(topic)}`;
      reading.scrollTop = 0;
    };
    navigation.addEventListener("click", (event) => {
      const button = (event.target as HTMLElement).closest<HTMLElement>("[data-help-topic]");
      if (button) selectTopic(Number(button.dataset.helpTopic));
    });
    navigation.addEventListener("keydown", (event) => {
      const button = (event.target as HTMLElement).closest<HTMLElement>("[data-help-topic]");
      if (!button) return;
      const topicButtons = [...navigation.querySelectorAll<HTMLElement>("[data-help-topic]")];
      const index = topicButtons.indexOf(button);
      if (index === -1) return;
      const key = (event as KeyboardEvent).key;
      let nextIndex: number | null = null;
      if (key === "ArrowDown") nextIndex = (index + 1) % topicButtons.length;
      else if (key === "ArrowUp") nextIndex = (index - 1 + topicButtons.length) % topicButtons.length;
      else if (key === "Home") nextIndex = 0;
      else if (key === "End") nextIndex = topicButtons.length - 1;
      if (nextIndex === null) return;
      event.preventDefault();
      selectTopic(nextIndex, true);
    });
    const applySearch = () => {
      const query = search.value.trim();
      if (!query) { selectTopic(selectedTopic); return; }
      clear.hidden = false;
      navigation.querySelectorAll("[aria-current]").forEach((button) => button.removeAttribute("aria-current"));
      const matches = filterHelpTopics(topics, query);
      const statusText = matches.length
        ? `Matches in ${matches.length} ${matches.length === 1 ? "topic" : "topics"}`
        : `No results for “${query}”. Try another word.`;
      searchStatus.textContent = statusText;
      reading.innerHTML = `<h2 id="help-topic-heading">Search results</h2>
        ${matches.length
          ? matches.map((topic) => `<section class="help-search__group"><h3>${escapeAttr(topic.title)}</h3>${topicBody(topic, true)}</section>`).join("")
          : `<p class="help-search__empty">No results for “${escapeAttr(query)}”. Try another word.</p>`}`;
      reading.scrollTop = 0;
    };
    search.addEventListener("input", applySearch);
    clear.addEventListener("click", () => { selectTopic(selectedTopic); search.focus(); });
    search.addEventListener("keydown", (event) => {
      if (event.key === "Escape" && search.value) {
        event.preventDefault();
        selectTopic(selectedTopic);
      }
    });
    reading.addEventListener("click", (event) => {
      const link = (event.target as HTMLElement).closest<HTMLAnchorElement>("a[href]");
      if (!link) return;
      const href = link.getAttribute("href")!;
      if (!href.startsWith("#")) return;
      event.preventDefault();
      const anchor = href.slice(1);
      const showAnswer = () => {
        const index = topics.findIndex((topic) => topic.answers.some((answer) => helpAnswerAnchor(answer.question) === anchor));
        if (index < 0) return;
        selectTopic(index);
        const answer = document.getElementById(anchor) as HTMLDetailsElement | null;
        if (answer) {
          answer.open = true;
          answer.scrollIntoView({ block: "start" });
          answer.querySelector<HTMLElement>("summary")?.focus({ preventScroll: true });
        }
      };
      // The same FAQ link opens written instructions outside the app or when the Library is closed.
      if (anchor === "sheep-apps" && openSheepApps) {
        void openSheepApps().then((opened) => {
          if (!opened) showAnswer();
        }, showAnswer);
      } else {
        showAnswer();
      }
    });
    selectTopic(0);
    search.disabled = false;
  } catch (err) {
    reading.innerHTML = `<h2 id="help-topic-heading">Help is unavailable</h2>
      <p>Couldn't load help: ${escapeAttr(errorMessage(err))}</p>
      <p><a href="${PROJECT_ISSUES_URL}" target="_blank" rel="noopener noreferrer">Get help on GitHub</a></p>`;
  }
}
