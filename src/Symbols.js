.pragma library

// The symbol palette's contents, one list per category in the order
// SymbolPalette.qml names them: [glyph, LaTeX, search words, package].
// {{cursor}} marks where the caret goes in a command with an argument.

var categories = [
    // Greek
    [
        ["α", "\\alpha", "alpha"], ["β", "\\beta", "beta"], ["γ", "\\gamma", "gamma"],
        ["δ", "\\delta", "delta"], ["ε", "\\epsilon", "epsilon"], ["ϵ", "\\varepsilon", "varepsilon epsilon"],
        ["ζ", "\\zeta", "zeta"], ["η", "\\eta", "eta"], ["θ", "\\theta", "theta"],
        ["ϑ", "\\vartheta", "vartheta theta"], ["ι", "\\iota", "iota"], ["κ", "\\kappa", "kappa"],
        ["λ", "\\lambda", "lambda"], ["μ", "\\mu", "mu"], ["ν", "\\nu", "nu"],
        ["ξ", "\\xi", "xi"], ["π", "\\pi", "pi"], ["ρ", "\\rho", "rho"],
        ["ϱ", "\\varrho", "varrho rho"], ["σ", "\\sigma", "sigma"], ["τ", "\\tau", "tau"],
        ["υ", "\\upsilon", "upsilon"], ["ϕ", "\\phi", "phi"], ["φ", "\\varphi", "varphi phi"],
        ["χ", "\\chi", "chi"], ["ψ", "\\psi", "psi"], ["ω", "\\omega", "omega"],
        ["Γ", "\\Gamma", "gamma"], ["Δ", "\\Delta", "delta"], ["Θ", "\\Theta", "theta"],
        ["Λ", "\\Lambda", "lambda"], ["Ξ", "\\Xi", "xi"], ["Π", "\\Pi", "pi"],
        ["Σ", "\\Sigma", "sigma"], ["Υ", "\\Upsilon", "upsilon"], ["Φ", "\\Phi", "phi"],
        ["Ψ", "\\Psi", "psi"], ["Ω", "\\Omega", "omega"]
    ],
    // Relations
    [
        ["≤", "\\leq", "less equal minore uguale"], ["≥", "\\geq", "greater equal maggiore uguale"],
        ["≠", "\\neq", "not equal diverso"], ["≈", "\\approx", "approx circa"],
        ["≡", "\\equiv", "equiv congruent"], ["∼", "\\sim", "sim similar"],
        ["≃", "\\simeq", "simeq"], ["≅", "\\cong", "cong isomorphic isomorfo"],
        ["∝", "\\propto", "propto proportional"], ["≪", "\\ll", "much less"],
        ["≫", "\\gg", "much greater"], ["∈", "\\in", "in element appartiene"],
        ["∉", "\\notin", "notin not element"], ["∋", "\\ni", "ni contains"],
        ["⊂", "\\subset", "subset sottoinsieme"], ["⊆", "\\subseteq", "subseteq sottoinsieme"],
        ["⊃", "\\supset", "supset"], ["⊇", "\\supseteq", "supseteq"],
        ["⊊", "\\subsetneq", "subsetneq proper", "amssymb"], ["⊥", "\\perp", "perp perpendicular"],
        ["∥", "\\parallel", "parallel"], ["∣", "\\mid", "mid divides"],
        ["≺", "\\prec", "prec"], ["≻", "\\succ", "succ"],
        ["⊢", "\\vdash", "vdash proves"], ["⊨", "\\models", "models"],
        ["≔", "\\coloneqq", "coloneqq define definition", "mathtools"]
    ],
    // Operators
    [
        ["±", "\\pm", "plus minus"], ["∓", "\\mp", "minus plus"],
        ["×", "\\times", "times per"], ["÷", "\\div", "divide"],
        ["·", "\\cdot", "cdot dot product"], ["∘", "\\circ", "circ compose"],
        ["∗", "\\ast", "ast star"], ["⊕", "\\oplus", "oplus direct sum"],
        ["⊗", "\\otimes", "otimes tensor"], ["∪", "\\cup", "cup union unione"],
        ["∩", "\\cap", "cap intersection intersezione"], ["∖", "\\setminus", "setminus difference"],
        ["∧", "\\wedge", "wedge and"], ["∨", "\\vee", "vee or"],
        ["a⁄b", "\\frac{{{cursor}}}{}", "frac fraction frazione"], ["√", "\\sqrt{{{cursor}}}", "sqrt root radice"],
        ["∑", "\\sum_{{{cursor}}}^{}", "sum somma"], ["∏", "\\prod_{{{cursor}}}^{}", "prod product prodotto"],
        ["∫", "\\int_{{{cursor}}}^{}", "int integral integrale"], ["∬", "\\iint", "iint double integral", "amsmath"],
        ["∮", "\\oint", "oint contour integral"], ["lim", "\\lim_{{{cursor}}}", "lim limit limite"],
        ["⋃", "\\bigcup_{{{cursor}}}", "bigcup union"], ["⋂", "\\bigcap_{{{cursor}}}", "bigcap intersection"],
        ["∂", "\\partial", "partial derivative derivata"], ["∇", "\\nabla", "nabla gradient"],
        ["xⁿ", "^{{{cursor}}}", "power superscript esponente apice"], ["xₙ", "_{{{cursor}}}", "subscript pedice"]
    ],
    // Arrows
    [
        ["→", "\\to", "to right arrow freccia"], ["←", "\\leftarrow", "left arrow"],
        ["↔", "\\leftrightarrow", "left right arrow"], ["↦", "\\mapsto", "mapsto maps"],
        ["⇒", "\\Rightarrow", "rightarrow implies"], ["⇐", "\\Leftarrow", "leftarrow"],
        ["⇔", "\\Leftrightarrow", "leftrightarrow iff"], ["⟹", "\\implies", "implies implica", "amsmath"],
        ["⟸", "\\impliedby", "impliedby", "amsmath"], ["⟺", "\\iff", "iff se e solo se"],
        ["⟶", "\\longrightarrow", "long right arrow"], ["↪", "\\hookrightarrow", "hookrightarrow injection"],
        ["↠", "\\twoheadrightarrow", "twoheadrightarrow surjection", "amssymb"], ["↑", "\\uparrow", "up arrow"],
        ["↓", "\\downarrow", "down arrow"], ["↗", "\\nearrow", "nearrow"],
        ["↘", "\\searrow", "searrow"], ["⇀", "\\rightharpoonup", "rightharpoonup weak"]
    ],
    // Logic and sets
    [
        ["∀", "\\forall", "forall per ogni"], ["∃", "\\exists", "exists esiste"],
        ["∄", "\\nexists", "nexists not exists", "amssymb"], ["¬", "\\neg", "neg not"],
        ["∅", "\\emptyset", "emptyset vuoto"], ["∞", "\\infty", "infty infinity infinito"],
        ["ℕ", "\\mathbb{N}", "naturals naturali", "amssymb"], ["ℤ", "\\mathbb{Z}", "integers interi", "amssymb"],
        ["ℚ", "\\mathbb{Q}", "rationals razionali", "amssymb"], ["ℝ", "\\mathbb{R}", "reals reali", "amssymb"],
        ["ℂ", "\\mathbb{C}", "complex complessi", "amssymb"], ["ℵ", "\\aleph", "aleph"],
        ["∴", "\\therefore", "therefore quindi", "amssymb"], ["∵", "\\because", "because", "amssymb"],
        ["⊤", "\\top", "top true"], ["⊥", "\\bot", "bot false"],
        ["ℓ", "\\ell", "ell"], ["ℏ", "\\hbar", "hbar planck"],
        ["℘", "\\wp", "wp weierstrass"], ["′", "\\prime", "prime"]
    ],
    // Accents, dots and delimiters
    [
        ["â", "\\hat{{{cursor}}}", "hat"], ["ā", "\\bar{{{cursor}}}", "bar"],
        ["a⃗", "\\vec{{{cursor}}}", "vec vector vettore"], ["ã", "\\tilde{{{cursor}}}", "tilde"],
        ["ȧ", "\\dot{{{cursor}}}", "dot derivative"], ["ä", "\\ddot{{{cursor}}}", "ddot"],
        ["x̅", "\\overline{{{cursor}}}", "overline closure chiusura"], ["x̲", "\\underline{{{cursor}}}", "underline"],
        ["⏞", "\\overbrace{{{cursor}}}^{}", "overbrace"], ["⏟", "\\underbrace{{{cursor}}}_{}", "underbrace"],
        ["…", "\\ldots", "ldots dots ellipsis puntini"], ["⋯", "\\cdots", "cdots dots"],
        ["⋮", "\\vdots", "vdots vertical dots"], ["⋱", "\\ddots", "ddots diagonal dots"],
        ["⟨⟩", "\\langle {{cursor}} \\rangle", "angle brackets langle rangle"], ["|x|", "\\lvert {{cursor}} \\rvert", "abs absolute value modulo", "amsmath"],
        ["‖x‖", "\\lVert {{cursor}} \\rVert", "norm norma", "amsmath"], ["⌊⌋", "\\lfloor {{cursor}} \\rfloor", "floor"],
        ["⌈⌉", "\\lceil {{cursor}} \\rceil", "ceil"], ["( )", "\\left( {{cursor}} \\right)", "left right parentheses parentesi"],
        ["°", "^\\circ", "degree gradi"]
    ]
];

// Every symbol as {glyph, body, command, words, package, category}.
function all() {
    var list = [];
    for (var c = 0; c < categories.length; ++c) {
        for (var i = 0; i < categories[c].length; ++i) {
            var entry = categories[c][i];
            list.push({
                glyph: entry[0],
                body: entry[1],
                command: entry[1].replace(/\{\{cursor\}\}/g, ""),
                words: entry[2],
                package: entry[3] || "",
                category: c
            });
        }
    }
    return list;
}

// The symbols of a category, or those whose command or words hold every
// word of the query, wherever they are.
function find(category, query) {
    var symbols = all();
    var words = query.toLowerCase().replace(/\\/g, " ").split(/\s+/).filter(function(word) {
        return word.length > 0;
    });
    return symbols.filter(function(symbol) {
        if (words.length === 0)
            return symbol.category === category;
        var haystack = (symbol.command + " " + symbol.words).toLowerCase();
        for (var i = 0; i < words.length; ++i) {
            if (haystack.indexOf(words[i]) < 0)
                return false;
        }
        return true;
    });
}
