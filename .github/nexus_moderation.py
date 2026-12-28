"""Nexus repository discussion triage; never fetch or execute submitted URLs."""
import json
import os
import re
import sys
from urllib.parse import urlsplit
from urllib.request import Request, urlopen

LABEL = "security-review"
URL = re.compile(r"https?://[^\s<>'\"\\\x60)]+", re.I)
FETCH = re.compile(r"\b(?:invoke-webrequest|invoke-restmethod|iwr|irm|curl(?:\.exe)?|wget(?:\.exe)?|downloadstring|downloadfile)\b", re.I)
DIRECT = re.compile(r"\|\s*(?:iex|invoke-expression|(?:ba|z)?sh|pwsh|powershell)(?:\.exe)?\b", re.I)
EXPR = re.compile(r"\b(?:iex|invoke-expression)\s*(?:\(|\s+\$)", re.I)
RUNFILE = re.compile(r"(?:[;\r\n]|&&)\s*(?:&\s+|(?:start-process|cmd(?:\.exe)?\s+/c|powershell(?:\.exe)?|pwsh(?:\.exe)?|bash|sh)\b)", re.I)
OUTFILE = re.compile(r"(?:-outfile\b|--output\b|(?:^|\s)-o\s|downloadfile\s*\()", re.I)
MINIMIZE = """mutation Hide($id: ID!) {
  minimizeComment(input: {subjectId: $id, classifier: SPAM}) {
    minimizedComment { isMinimized minimizedReason }
  }
}"""
COMMENT_STATE = """query Comment($id: ID!) {
  node(id: $id) {
    ... on IssueComment { isMinimized viewerCanMinimize }
    ... on PullRequestReviewComment { isMinimized viewerCanMinimize }
  }
}"""

def classify(text, author="", hosts=(), authors=()):
    """Return only a constant reason; never log the submitted text."""
    if author.casefold() in authors:
        return "previously-reported-spam-account"
    text = re.sub(r"[\u200b-\u200f\u202a-\u202e\u2060\ufeff]", "", text or "")
    for match in URL.finditer(text):
        try:
            host = (urlsplit(match.group()).hostname or "").lower().rstrip(".")
        except ValueError:
            continue
        if any(host == h or host.endswith("." + h) for h in hosts):
            return "known-blocked-host"
    # Consider a small local command window around each URL. A lone word,
    # support link, or download command is not a reason to hide a comment.
    for match in URL.finditer(text):
        window = text[max(0, match.start()-240):match.end()+400]
        if not FETCH.search(window):
            continue
        if DIRECT.search(window) or EXPR.search(window):
            return "remote-download-and-execute"
        if OUTFILE.search(window) and RUNFILE.search(window):
            return "download-and-launch"
    return None

class GitHub:
    def __init__(self, token, repo):
        self.token = token
        self.repo = repo
    def request(self, path, method="GET", body=None):
        data = None if body is None else json.dumps(body).encode()
        req = Request("https://api.github.com"+path, data=data, method=method, headers={
            "Authorization": "Bearer "+self.token, "Accept": "application/vnd.github+json",
            "Content-Type": "application/json", "X-GitHub-Api-Version": "2022-11-28",
            "User-Agent": "nexus-community-triage"})
        with urlopen(req, timeout=20) as response:
            return json.load(response) if response.status != 204 else {}
    def graphql(self, query, node_id):
        result = self.request("/graphql", "POST", {"query":query, "variables":{"id":node_id}})
        if result.get("errors"):
            raise RuntimeError("GitHub GraphQL moderation request failed")
        return result["data"]
    def get_comment(self, comment_id, inline=False):
        family = "pulls" if inline else "issues"
        return self.request(f"/repos/{self.repo}/{family}/comments/{int(comment_id)}")
    def get_issue(self, number):
        return self.request(f"/repos/{self.repo}/issues/{int(number)}")
    def hide(self, node_id):
        state = self.graphql(COMMENT_STATE, node_id)["node"] or {}
        if state.get("isMinimized"):
            return "already-hidden"
        if not state.get("viewerCanMinimize"):
            return "review-required-permission"
        result = self.graphql(MINIMIZE, node_id)["minimizeComment"]["minimizedComment"]
        if not result.get("isMinimized"):
            raise RuntimeError("Unexpected moderation response")
        return "hidden"
    def label(self, number):
        # Existing label is idempotent. Create it only upon a hit.
        from urllib.error import HTTPError
        try:
            self.request(f"/repos/{self.repo}/labels/{LABEL}")
        except HTTPError as exc:
            if exc.code != 404:
                raise
            try:
                self.request(f"/repos/{self.repo}/labels", "POST",
                             {"name": LABEL, "color": "D93F0B", "description": "Potential unsafe content; maintainer review requested"})
            except HTTPError as conflict:
                if conflict.code != 422:
                    raise
        self.request(f"/repos/{self.repo}/issues/{int(number)}/labels", "POST", {"labels":[LABEL]})

def handle(event, payload, api, hosts=(), authors=()):
    """Read latest event content; identify it using GitHub's event IDs."""
    if event in ("issue_comment", "pull_request_review_comment"):
        inline = event == "pull_request_review_comment"
        parent = payload["pull_request"] if inline else payload["issue"]
        number = int(parent["number"])
        comment_id = int(payload["comment"]["id"])
        current = api.get_comment(comment_id, inline)
        reason = classify(current.get("body"), (current.get("user") or {}).get("login", ""), hosts, authors)
        if reason:
            from urllib.error import HTTPError, URLError
            try:
                action = api.hide(current["node_id"])
            except (HTTPError, URLError, RuntimeError):
                action = "review-required-error"
            return {"number":number,"comment":comment_id,"kind":"inline" if inline else "comment",
                    "reason":reason,"action":action}
    elif event in ("issues", "pull_request_target"):
        parent = payload["issue"] if event == "issues" else payload["pull_request"]
        number = int(parent["number"])
        current = api.get_issue(number)
        reason = classify((current.get("title") or "")+"\n"+(current.get("body") or ""),
                          (current.get("user") or {}).get("login", ""), hosts, authors)
        if reason:
            api.label(number)
            return {"number":number,"kind":"issue-or-pr","reason":reason,"action":"review-required"}
    return None

def main():
    event = os.environ["GITHUB_EVENT_NAME"]
    with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as f:
        payload = json.load(f)
    repo = os.environ["GITHUB_REPOSITORY"]
    if payload.get("repository", {}).get("full_name","").casefold() != repo.casefold():
        raise RuntimeError("Unexpected repository identity")
    hosts = tuple(h.strip().lower().rstrip(".") for h in re.split(r"[,;\s]+", os.environ.get("NEXUS_BLOCKED_HOSTS","")) if h.strip())
    authors = tuple(a.strip().casefold() for a in re.split(r"[,;\s]+", os.environ.get("NEXUS_BLOCKED_AUTHORS","")) if a.strip())
    result = handle(event, payload, GitHub(os.environ["GH_TOKEN"],repo),hosts,authors)
    if result:
        # Safe machine-readable receipt. No body, username or submitted URL.
        print("NEXUS_MODERATION "+json.dumps(result, separators=(",",":")))
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as f:
            f.write("### Community security review\n\n")
            f.write(f"#{result['number']} — {result['action']} ({result['reason']})\n")
    else:
        print("No high-risk combination detected.")
if __name__ == "__main__":
    main()
