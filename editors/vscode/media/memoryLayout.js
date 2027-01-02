"use strict";

const vscode = acquireVsCodeApi();
const layout = document.getElementById("layout");

function element(tag, text, className) {
    const node = document.createElement(tag);
    if (text !== undefined) node.textContent = text;
    if (className) node.className = className;
    return node;
}

function instanceSelect(state) {
    const label = element("label", "Instance", "instance");
    const select = element("select");
    select.dataset.focus = "instance";
    if (!state.instance) {
        const placeholder = element("option", "Select an instance");
        placeholder.disabled = true;
        placeholder.selected = true;
        select.append(placeholder);
    }
    for (const name of state.instances) {
        const option = element("option", name);
        option.value = name;
        option.selected = name === state.instance;
        select.append(option);
    }
    select.addEventListener("change", () => vscode.postMessage({ action: "select", instance: select.value }));
    label.append(select);
    return label;
}

function summary(state) {
    const list = element("dl", undefined, "summary");
    for (const [name, value] of [
        ["Size", state.size],
        ["Alignment", state.alignment],
        ["Padding", state.padding]
    ]) {
        const metric = element("div");
        metric.append(element("dt", name), element("dd", `${value} ${String(value) === "1" ? "byte" : "bytes"}`));
        list.append(metric);
    }
    return list;
}

function table(rows) {
    const table = element("table");
    const columns = element("tr");
    for (const name of ["Offset", "Size", "Type", "Name"]) {
        const header = element("th", name);
        header.scope = "col";
        columns.append(header);
    }
    const head = element("thead");
    head.append(columns);
    const body = element("tbody");
    for (const row of rows) {
        const line = element("tr", undefined, row.kind);
        line.append(element("td", row.offset, "number"), element("td", row.size, "number"), element("td", row.type, "type"));
        const content = element("td");
        content.style.paddingInlineStart = `calc(var(--cell-padding) + ${row.depth} * 1em)`;
        if (row.expandable) {
            const button = element("button", `${row.expanded ? "−" : "+"} ${row.name}`);
            button.type = "button";
            button.dataset.focus = row.key;
            button.addEventListener("click", () => vscode.postMessage({ action: "toggle", key: row.key }));
            content.append(button);
        } else {
            content.append(element("span", row.name));
        }
        if (row.note) content.append(element("small", row.note));
        line.append(content);
        body.append(line);
    }
    table.append(head, body);
    return table;
}

window.addEventListener("message", ({ data: state }) => {
    const focus = document.activeElement?.dataset.focus;
    const heading = element("header");
    heading.append(element("h1", state.instance ?? state.name ?? "Memory Layout"));
    if (state.target) heading.append(element("p", state.target, "target"));
    layout.replaceChildren(heading);
    if (state.instances?.length > 1) layout.append(instanceSelect(state));
    if (state.stale) layout.append(element("p", `Layout is out of date. ${state.stale}`, "notice"));
    if (state.status === "ready") layout.append(summary(state), table(state.rows));
    else if (state.message) layout.append(element("p", state.message, "notice"));
    else if (state.status === "loading") layout.append(element("p", "Loading layout…", "notice"));
    if (focus) [...layout.querySelectorAll("[data-focus]")].find(node => node.dataset.focus === focus)?.focus();
});

vscode.postMessage({ action: "ready" });