/**
 * Escaping for HTML that the dashboard builds from topology, node and server data.
 *
 * escapeHtml(value): the value as text or as a quoted attribute value.
 * jsArg(value): the value as a string argument of an inline event handler,
 *   e.g. onclick="viewNodeLog(${jsArg(node.name)})".
 */
function escapeHtml(value) {
    return String(value ?? '')
        .replace(/&/g, '&amp;')
        .replace(/</g, '&lt;')
        .replace(/>/g, '&gt;')
        .replace(/"/g, '&quot;')
        .replace(/'/g, '&#39;');
}

function jsArg(value) {
    return escapeHtml(JSON.stringify(String(value ?? '')));
}
