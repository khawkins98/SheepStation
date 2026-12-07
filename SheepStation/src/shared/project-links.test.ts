import { describe, expect, it } from "vitest";
import { PROJECT_ISSUES_URL, PROJECT_REPO_URL, projectFileUrl } from "./project-links.ts";

describe("project links (#3651)", () => {
  it("names the public repository and derives every link from it", () => {
    expect(PROJECT_REPO_URL).toBe("https://github.com/khawkins98/sheepstation");
    expect(PROJECT_ISSUES_URL).toBe(`${PROJECT_REPO_URL}/issues`);
    expect(projectFileUrl("docs/INSTALLER-MEDIA.md"))
      .toBe(`${PROJECT_REPO_URL}/blob/main/docs/INSTALLER-MEDIA.md`);
  });
});
