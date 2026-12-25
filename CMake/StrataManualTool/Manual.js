// The Manual's search: every word typed must stand in a section's page title, heading or text (ManualIndex.js holds the
// sections). Headings and titles count more than the text. Runs from a file on disk, without a server.
(function () {
	"use strict";

	const c_MaxResults = 20;
	const c_SnippetLength = 150;
	const field = document.getElementById("search");
	const results = document.getElementById("results");
	const sections = (window.StrataManualIndex || []).map((section) => ({
		section,
		title: section.title.toLowerCase(),
		heading: section.heading.toLowerCase(),
		text: section.text.toLowerCase()
	}));
	let selected = -1;

	function getWords() {
		return field.value.toLowerCase().split(/\s+/).filter((word) => word.length > 0);
	}

	// How well a section fits, 0 when a word is missing.
	function score(entry, words) {
		let total = entry.heading === words.join(" ") ? 40 : 0;
		for (const word of words) {
			if (entry.heading.includes(word))
				total += entry.heading.startsWith(word) ? 20 : 12;
			else if (entry.title.includes(word))
				total += 6;
			else if (entry.text.includes(word))
				total += 1 + Math.min(entry.text.split(word).length - 1, 4);
			else
				return 0;
		}
		return total;
	}

	// The text with the words marked, built from text nodes: nothing typed or indexed is ever read as HTML.
	function appendMarked(element, text, words) {
		const lower = text.toLowerCase();
		let index = 0;
		while (index < text.length) {
			let found = text.length;
			let length = 0;
			for (const word of words) {
				const at = lower.indexOf(word, index);
				if (at >= 0 && at < found) {
					found = at;
					length = word.length;
				}
			}
			element.append(text.slice(index, found));
			if (length === 0)
				break;
			const mark = document.createElement("mark");
			mark.textContent = text.slice(found, found + length);
			element.append(mark);
			index = found + length;
		}
	}

	function makeSnippet(entry, words) {
		const positions = words.map((word) => entry.text.indexOf(word)).filter((at) => at >= 0);
		let start = Math.max(0, (positions.length > 0 ? Math.min(...positions) : 0) - 40);
		if (start > 0)
			start = entry.text.indexOf(" ", start) + 1;
		const text = entry.section.text;
		return (start > 0 ? "... " : "") + text.slice(start, start + c_SnippetLength) + (start + c_SnippetLength < text.length ? " ..." : "");
	}

	function select(index) {
		const links = results.querySelectorAll("a");
		if (links.length === 0)
			return;
		if (selected >= 0)
			links[selected].classList.remove("selected");
		selected = (index + links.length) % links.length;
		links[selected].classList.add("selected");
		links[selected].scrollIntoView({ block: "nearest" });
	}

	function update() {
		const words = getWords();
		results.replaceChildren();
		selected = -1;
		results.hidden = words.length === 0;
		if (words.length === 0)
			return;
		const found = sections.map((entry) => ({ entry, score: score(entry, words) })).filter((match) => match.score > 0);
		found.sort((a, b) => b.score - a.score);
		for (const { entry } of found.slice(0, c_MaxResults)) {
			const link = document.createElement("a");
			link.href = entry.section.page + "#" + entry.section.anchor;
			const same = entry.section.heading === entry.section.title;
			appendMarked(link, same ? entry.section.title : entry.section.title + " \u203a " + entry.section.heading, words);
			const snippet = document.createElement("small");
			appendMarked(snippet, makeSnippet(entry, words), words);
			link.append(snippet);
			results.append(link);
		}
		if (found.length === 0) {
			const nothing = document.createElement("p");
			nothing.textContent = "Nothing in the Manual has these words.";
			results.append(nothing);
		}
		else
			select(0);
	}

	field.addEventListener("input", update);
	field.addEventListener("focus", update);
	field.addEventListener("keydown", (event) => {
		if (event.key === "ArrowDown" || event.key === "ArrowUp") {
			select(selected + (event.key === "ArrowDown" ? 1 : -1));
			event.preventDefault();
		}
		else if (event.key === "Enter" && selected >= 0)
			results.querySelectorAll("a")[selected].click();
		else if (event.key === "Escape") {
			results.hidden = true;
			field.blur();
		}
	});
	results.addEventListener("click", () => {
		results.hidden = true;
	});
	document.addEventListener("mousedown", (event) => {
		if (!event.target.closest(".search"))
			results.hidden = true;
	});
	document.addEventListener("keydown", (event) => {
		if (event.key === "/" && document.activeElement !== field) {
			field.focus();
			field.select();
			event.preventDefault();
		}
	});
}());
