.pragma library

// The slash menu: typing "/" at the start of a word opens it, the letters
// after the slash narrow it, and Enter writes the chosen snippet in place of
// what was typed. The snippets come from backend.snippets(), each one
// {trigger: "frac", label: "Fraction", body: "\\frac{{{cursor}}}{}"}.

// Which snippets the menu offers for what follows the slash, best first.
// query is what the writer has typed after "/", possibly empty; snippets is
// every snippet there is. Return the ones to show, in the order to show them.
//
// A bare "/" offers everything, in the file's order. Past that, a trigger
// that starts with the query comes first, then one that holds it, then a
// label with a word that starts with it ("eq" finds "Display equation").
// Shorter triggers win a tie, so "/s" lands on "sum" before "signature".
function matchSnippets(snippets, query) {
    var q = query.toLowerCase();
    if (q.length === 0)
        return snippets.slice();
    var score = function(snippet) {
        var trigger = snippet.trigger.toLowerCase();
        if (trigger.indexOf(q) === 0)
            return 0;
        if (trigger.indexOf(q) > 0)
            return 1;
        var words = snippet.label.toLowerCase().split(/[^a-z0-9]+/);
        return words.some(function(word) { return word.indexOf(q) === 0; }) ? 2 : -1;
    };
    return snippets
        .map(function(snippet) { return { snippet: snippet, score: score(snippet) }; })
        .filter(function(item) { return item.score >= 0; })
        .sort(function(a, b) {
            return a.score - b.score || a.snippet.trigger.length - b.snippet.trigger.length;
        })
        .map(function(item) { return item.snippet; });
}

function pad(number) {
    return number < 10 ? "0" + number : String(number);
}

// The snippet's text as it is written into the document, and where in it the
// caret lands: at {{cursor}}, or past the end when the body names no place.
// {{date}} and {{time}} are now, in ISO order so they sort as text.
function expand(body, now) {
    var date = now || new Date();
    var text = body
        .replace(/\{\{date\}\}/g, date.getFullYear() + "-" + pad(date.getMonth() + 1)
                                  + "-" + pad(date.getDate()))
        .replace(/\{\{time\}\}/g, pad(date.getHours()) + ":" + pad(date.getMinutes()));
    var caret = text.indexOf("{{cursor}}");
    if (caret < 0)
        return { text: text, caret: text.length };
    return { text: text.replace(/\{\{cursor\}\}/g, ""), caret: caret };
}

// A slash opens the menu only where a command can start: at the start of a
// line or after a space or an opening bracket, so "a/b", "http://" and
// "1/2" stay what they are.
function opensMenuAfter(previousCharacter) {
    return previousCharacter === "" || /[\s(\[{]/.test(previousCharacter);
}
