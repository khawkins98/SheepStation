import { describe, expect, it } from "vitest";
import faq from "../../../docs/FAQ.md?raw";
import { filterHelpTopics, helpAnswerAnchor, parseHelpTopics } from "./window";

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
  });
});
