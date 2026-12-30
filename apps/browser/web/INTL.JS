// Intl for pages: DOM.JS runs this file, with navigator, the first time a script reaches Intl.
// Intl: locales of the languages the browser knows words for (English and Polish), others
// formatted like English with their own separators. The time zone is the one of Date.
const Intl = (() => {
  const defaultLocale = () => (typeof navigator !== "undefined" && navigator.language) || "en-US";
  function canonicalTag(tag) {
    if (typeof tag !== "string" && !(tag instanceof Object)) throw new TypeError("Language ID should be string or object.");
    if (tag instanceof Locale) return tag.toString();
    tag = String(tag);
    if (!/^[A-Za-z]{2,8}(-[A-Za-z0-9]{1,8})*$/.test(tag) || /^[A-Za-z]{4}(-|$)/.test(tag))
      throw new RangeError("Incorrect locale information provided");
    const parts = tag.split("-");
    parts[0] = parts[0].toLowerCase();
    for (let i = 1; i < parts.length; ++i) {
      const p = parts[i];
      if (p.length === 1) { for (let k = i; k < parts.length; ++k) parts[k] = parts[k].toLowerCase(); break; }
      parts[i] = p.length === 2 && /^[A-Za-z]+$/.test(p) ? p.toUpperCase()
        : p.length === 4 && /^[A-Za-z]+$/.test(p) ? p[0].toUpperCase() + p.slice(1).toLowerCase() : p.toLowerCase();
    }
    return parts.join("-");
  }
  function getCanonicalLocales(locales) {
    if (locales === undefined) return [];
    const list = typeof locales === "string" || locales instanceof Locale ? [locales] : Array.from(Object(locales));
    const out = [];
    for (const l of list) { const c = canonicalTag(l); if (!out.includes(c)) out.push(c); }
    return out;
  }
  function pickLocale(locales) {
    const list = getCanonicalLocales(locales);
    return (list[0] || defaultLocale()).replace(/-u-.*$/, "");
  }
  const language = locale => locale.split("-")[0];
  const polish = locale => language(locale) === "pl";
  function option(options, name, allowed, fallback) {
    let v = options[name];
    if (v === undefined) return fallback;
    v = String(v);
    if (allowed && !allowed.includes(v)) throw new RangeError(`Value ${v} out of range for Intl options property ${name}`);
    return v;
  }
  function numberOption(options, name, min, max, fallback) {
    let v = options[name];
    if (v === undefined) return fallback;
    v = Number(v);
    if (!(v >= min && v <= max)) throw new RangeError(`${name} value is out of range.`);
    return Math.floor(v);
  }
  const toOptions = options => options === undefined ? Object.create(null) : Object(options);
  const supportedLocalesOf = locales => getCanonicalLocales(locales);
  function tagged(cls, name) {
    Object.defineProperty(cls.prototype, Symbol.toStringTag, { value: "Intl." + name, configurable: true });
    Object.defineProperty(cls, "supportedLocalesOf", { value: supportedLocalesOf, writable: true, configurable: true });
  }

  // Separators of numbers by language
  function separators(locale) {
    const l = language(locale), region = locale.split("-")[1];
    if (["pl", "fr", "ru", "uk", "cs", "sk", "sv", "fi", "nb", "no", "hu", "bg", "lt", "lv", "et"].includes(l))
      return { group: " ", decimal: ",", minGroup: l === "pl" || l === "es" ? 2 : 1 };
    if (["de", "it", "es", "nl", "pt", "da", "tr", "id", "ro", "hr", "sl", "el", "sr"].includes(l) && !(l === "pt" && region === "PT" && false))
      return { group: ".", decimal: ",", minGroup: l === "es" ? 2 : 1 };
    if (l === "de" && region === "CH") return { group: "’", decimal: ".", minGroup: 1 };
    return { group: ",", decimal: ".", minGroup: 1 };
  }
  const currencySymbols = { USD: "$", EUR: "€", GBP: "£", JPY: "¥", PLN: "zł", CNY: "CN¥", INR: "₹", KRW: "₩", RUB: "RUB", CHF: "CHF" };
  function roundTo(x, max) {
    // the digits of x rounded to max fraction digits, as text without exponent
    let text = Math.abs(x).toFixed(Math.min(100, max));
    return text;
  }
  class NumberFormat {
    constructor(locales, options) {
      options = toOptions(options);
      const locale = pickLocale(locales);
      const style = option(options, "style", ["decimal", "percent", "currency", "unit"], "decimal");
      const currency = options.currency === undefined ? undefined : String(options.currency).toUpperCase();
      if (style === "currency" && currency === undefined) throw new TypeError("Currency code is required with currency style.");
      const notation = option(options, "notation", ["standard", "scientific", "engineering", "compact"], "standard");
      const minFDefault = style === "currency" ? (currency === "JPY" || currency === "KRW" ? 0 : 2) : 0;
      const maxFDefault = style === "currency" ? minFDefault : style === "percent" ? 0 : notation === "compact" ? 0 : 3;
      const minimumFractionDigits = numberOption(options, "minimumFractionDigits", 0, 100, undefined);
      let maximumFractionDigits = numberOption(options, "maximumFractionDigits", 0, 100, undefined);
      const minF = minimumFractionDigits ?? Math.min(minFDefault, maximumFractionDigits ?? minFDefault);
      const maxF = maximumFractionDigits ?? Math.max(minF, maxFDefault);
      if (minF > maxF) throw new RangeError("maximumFractionDigits value is out of range.");
      const minimumSignificantDigits = numberOption(options, "minimumSignificantDigits", 1, 21, undefined);
      const maximumSignificantDigits = numberOption(options, "maximumSignificantDigits", 1, 21, undefined);
      let grouping = options.useGrouping;
      grouping = grouping === undefined ? (notation === "compact" ? "min2" : "auto") : grouping === false || grouping === "false" ? false : String(grouping) === "true" ? "always" : String(grouping);
      this._o = {
        locale, numberingSystem: "latn", style,
        ...(style === "currency" ? { currency, currencyDisplay: option(options, "currencyDisplay", ["code", "symbol", "narrowSymbol", "name"], "symbol"), currencySign: option(options, "currencySign", ["standard", "accounting"], "standard") } : {}),
        ...(style === "unit" ? { unit: String(options.unit), unitDisplay: option(options, "unitDisplay", ["short", "narrow", "long"], "short") } : {}),
        minimumIntegerDigits: numberOption(options, "minimumIntegerDigits", 1, 21, 1),
        minimumFractionDigits: minF, maximumFractionDigits: maxF,
        ...(minimumSignificantDigits !== undefined || maximumSignificantDigits !== undefined ? { minimumSignificantDigits: minimumSignificantDigits ?? 1, maximumSignificantDigits: maximumSignificantDigits ?? 21 } : {}),
        useGrouping: grouping, notation,
        ...(notation === "compact" ? { compactDisplay: option(options, "compactDisplay", ["short", "long"], "short") } : {}),
        signDisplay: option(options, "signDisplay", ["auto", "never", "always", "exceptZero", "negative"], "auto"),
        roundingIncrement: 1, roundingMode: "halfExpand", roundingPriority: "auto", trailingZeroDisplay: "auto",
      };
    }
    get format() { const self = this; return x => partsText(self.formatToParts(x)); }
    resolvedOptions() { return { ...this._o }; }
    formatToParts(x) {
      const o = this._o;
      if (typeof x === "bigint") x = Number(x);
      x = Number(x);
      const parts = [];
      const sep = separators(o.locale);
      const negative = x < 0 || Object.is(x, -0);
      if (isNaN(x)) parts.push({ type: "nan", value: "NaN" });
      else if (!isFinite(x)) parts.push({ type: "infinity", value: "∞" });
      else {
        let v = Math.abs(x);
        if (o.style === "percent") v *= 100;
        let compact = "";
        if (o.notation === "compact") {
          const pl = polish(o.locale), long = o.compactDisplay === "long";
          const steps = pl ? (long ? [[1e12, " biliona"], [1e9, " miliarda"], [1e6, " miliona"], [1e3, " tysiąca"]] : [[1e12, " bln"], [1e9, " mld"], [1e6, " mln"], [1e3, " tys."]])
            : (long ? [[1e12, " trillion"], [1e9, " billion"], [1e6, " million"], [1e3, " thousand"]] : [[1e12, "T"], [1e9, "B"], [1e6, "M"], [1e3, "K"]]);
          for (const [size, word] of steps)
            if (v >= size) { v /= size; compact = word; break; }
        }
        let text;
        if (o.maximumSignificantDigits !== undefined) {
          text = v === 0 ? "0" : Number(v.toPrecision(o.maximumSignificantDigits)).toString();
          if (/e/.test(text)) text = Number(text).toFixed(20).replace(/\.?0+$/, "");
        } else if (o.notation === "compact" && o.maximumFractionDigits === 0 && v < 100 && compact) {
          text = Number(v.toPrecision(2)).toString();
        } else {
          text = roundTo(v, o.maximumFractionDigits);
          if (text.includes(".")) {
            let [i, f] = text.split(".");
            while (f.length > o.minimumFractionDigits && f.endsWith("0")) f = f.slice(0, -1);
            text = f ? i + "." + f : i;
          }
          if (o.minimumFractionDigits > 0) {
            let [i, f = ""] = text.split(".");
            while (f.length < o.minimumFractionDigits) f += "0";
            text = i + "." + f;
          }
        }
        let [integer, fraction] = text.split(".");
        while (integer.length < o.minimumIntegerDigits) integer = "0" + integer;
        const signNeeded = o.signDisplay === "always" || (o.signDisplay === "exceptZero" && Number(text) !== 0)
          ? true : o.signDisplay === "never" ? false : null;
        const minus = negative && Number(text) !== 0 || (negative && o.signDisplay === "auto" && Number(text) === 0 && Object.is(x, -0));
        if (minus && o.signDisplay !== "never") parts.push({ type: "minusSign", value: "-" });
        else if (signNeeded) parts.push({ type: "plusSign", value: "+" });
        const currencyFirst = o.style === "currency" && !polish(o.locale) && separators(o.locale).decimal === ".";
        const currencyText = o.style === "currency" ? (o.currencyDisplay === "code" ? o.currency : o.currencyDisplay === "name" ? o.currency : currencySymbols[o.currency] || o.currency) : "";
        if (currencyFirst) parts.push({ type: "currency", value: currencyText });
        const groups = [];
        const minGroup = o.useGrouping === "min2" ? 2 : sep.minGroup;
        if (o.useGrouping !== false && integer.length >= 4 + (minGroup - 1)) {
          let rest = integer;
          while (rest.length > 3) { groups.unshift(rest.slice(-3)); rest = rest.slice(0, -3); }
          groups.unshift(rest);
        } else groups.push(integer);
        groups.forEach((g, i) => { if (i) parts.push({ type: "group", value: sep.group }); parts.push({ type: "integer", value: g }); });
        if (fraction !== undefined) { parts.push({ type: "decimal", value: sep.decimal }); parts.push({ type: "fraction", value: fraction }); }
        if (compact) {
          if (/^\s/.test(compact)) parts.push({ type: "literal", value: compact[0] });
          parts.push({ type: "compact", value: compact.trim() });
        }
        if (o.style === "percent") { if (separators(o.locale).decimal === ",") parts.push({ type: "literal", value: " " }); parts.push({ type: "percentSign", value: "%" }); }
        if (o.style === "currency" && !currencyFirst) { parts.push({ type: "literal", value: " " }); parts.push({ type: "currency", value: currencyText }); }
        if (o.style === "unit") { parts.push({ type: "literal", value: " " }); parts.push({ type: "unit", value: o.unit }); }
      }
      return parts;
    }
    formatRange(a, b) { return this.format(a) + "–" + this.format(b); }
    formatRangeToParts(a, b) { return [...this.formatToParts(a), { type: "literal", value: "–" }, ...this.formatToParts(b)]; }
  }
  tagged(NumberFormat, "NumberFormat");
  const partsText = parts => parts.map(p => p.value).join("");

  // Dates
  const names = {
    en: {
      months: ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"],
      weekdays: ["Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"],
    },
    pl: {
      months: ["styczeń", "luty", "marzec", "kwiecień", "maj", "czerwiec", "lipiec", "sierpień", "wrzesień", "październik", "listopad", "grudzień"],
      monthsOf: ["stycznia", "lutego", "marca", "kwietnia", "maja", "czerwca", "lipca", "sierpnia", "września", "października", "listopada", "grudnia"],
      short: ["sty", "lut", "mar", "kwi", "maj", "cze", "lip", "sie", "wrz", "paź", "lis", "gru"],
      weekdays: ["niedziela", "poniedziałek", "wtorek", "środa", "czwartek", "piątek", "sobota"],
      shortDays: ["niedz.", "pon.", "wt.", "śr.", "czw.", "pt.", "sob."],
    },
  };
  // zone (from DOM.JS): zone() names the zone of the system, zone(name, time) gives the
  // minutes a zone adds to UTC then, or null for zones the system does not know
  function systemZone() {
    const named = typeof zone === "function" ? zone() : null;
    if (named) return named;
    const offset = new Date().getTimezoneOffset();
    if (offset === 0) return "UTC";
    const h = -offset / 60;
    return Number.isInteger(h) ? "Etc/GMT" + (h > 0 ? "-" : "+") + Math.abs(h) : "UTC";
  }
  // Minutes the zone adds to UTC at a time: UTC, Etc/GMT+n, the zones the system knows;
  // others count as the zone of the system
  function zoneOffset(name, time) {
    if (name === "UTC") return 0;
    const fixed = /^Etc\/GMT([+-])(\d{1,2})$/i.exec(name);
    if (fixed) return (fixed[1] === "+" ? -60 : 60) * Number(fixed[2]);
    const known = typeof zone === "function" ? zone(name, time) : null;
    return typeof known === "number" ? known : -new Date(time).getTimezoneOffset();
  }
  function offsetName(minutes) {
    if (!minutes) return "GMT";
    const a = Math.abs(minutes);
    return "GMT" + (minutes < 0 ? "-" : "+") + Math.floor(a / 60) + (a % 60 ? ":" + String(a % 60).padStart(2, "0") : "");
  }
  class DateTimeFormat {
    constructor(locales, options) {
      options = toOptions(options);
      const locale = pickLocale(locales);
      let timeZone = options.timeZone === undefined ? systemZone() : String(options.timeZone);
      if (/^(utc|gmt|etc\/utc|etc\/gmt|z)$/i.test(timeZone)) timeZone = "UTC";
      else if (!/^[A-Za-z_+\-\/0-9]+$/.test(timeZone)) throw new RangeError(`Invalid time zone specified: ${timeZone}`);
      const o = { locale, calendar: "gregory", numberingSystem: "latn", timeZone };
      const fields = ["weekday", "era", "year", "month", "day", "dayPeriod", "hour", "minute", "second", "fractionalSecondDigits", "timeZoneName"];
      const allowed = {
        weekday: ["narrow", "short", "long"], era: ["narrow", "short", "long"], year: ["numeric", "2-digit"],
        month: ["numeric", "2-digit", "narrow", "short", "long"], day: ["numeric", "2-digit"], dayPeriod: ["narrow", "short", "long"],
        hour: ["numeric", "2-digit"], minute: ["numeric", "2-digit"], second: ["numeric", "2-digit"], fractionalSecondDigits: null,
        timeZoneName: ["short", "long", "shortOffset", "longOffset", "shortGeneric", "longGeneric"],
      };
      let any = false;
      for (const f of fields) {
        const v = f === "fractionalSecondDigits" ? numberOption(options, f, 1, 3, undefined) : option(options, f, allowed[f], undefined);
        if (v !== undefined) { o[f] = v; any = true; }
      }
      const dateStyle = option(options, "dateStyle", ["full", "long", "medium", "short"], undefined);
      const timeStyle = option(options, "timeStyle", ["full", "long", "medium", "short"], undefined);
      if ((dateStyle || timeStyle) && any) throw new TypeError("Can't set option dateStyle when other date-time fields are set");
      if (dateStyle) o.dateStyle = dateStyle;
      if (timeStyle) o.timeStyle = timeStyle;
      if (!any && !dateStyle && !timeStyle) { o.year = "numeric"; o.month = "numeric"; o.day = "numeric"; }
      if (o.hour !== undefined || timeStyle) {
        const h12 = options.hour12 !== undefined ? !!options.hour12 : options.hourCycle !== undefined ? /h1[12]/.test(options.hourCycle) : language(locale) === "en" && locale !== "en-GB";
        o.hourCycle = h12 ? "h12" : "h23";
        o.hour12 = h12;
      }
      this._o = o;
    }
    get format() { const self = this; return d => partsText(self.formatToParts(d)); }
    resolvedOptions() { return { ...this._o }; }
    formatToParts(date) {
      const o = this._o;
      const d = date === undefined ? new Date() : new Date(typeof date === "object" ? date.valueOf() : Number(date));
      if (isNaN(d)) throw new RangeError("Invalid time value");
      const offset = zoneOffset(o.timeZone, d.valueOf());
      const z = new Date(d.valueOf() + offset * 60000);
      const get = {
        year: z.getUTCFullYear(), month: z.getUTCMonth(), day: z.getUTCDate(), weekday: z.getUTCDay(),
        hour: z.getUTCHours(), minute: z.getUTCMinutes(), second: z.getUTCSeconds(), ms: z.getUTCMilliseconds(),
      };
      const pl = polish(o.locale), en = !pl, l = language(o.locale);
      const N = pl ? names.pl : names.en;
      const two = v => String(v).padStart(2, "0");
      let opt = { ...o };
      if (o.dateStyle) Object.assign(opt, o.dateStyle === "full" ? { weekday: "long", year: "numeric", month: "long", day: "numeric" }
        : o.dateStyle === "long" ? { year: "numeric", month: "long", day: "numeric" }
        : o.dateStyle === "medium" ? { year: "numeric", month: "short", day: "numeric" } : { year: "2-digit", month: "numeric", day: "numeric" });
      if (o.timeStyle) Object.assign(opt, { hour: "numeric", minute: "2-digit" }, o.timeStyle !== "short" ? { second: "2-digit" } : {});
      const parts = [];
      const push = (type, value) => parts.push({ type, value: String(value) });
      const lit = v => parts.push({ type: "literal", value: v });
      const monthText = () => {
        const m = get.month;
        if (opt.month === "long") return pl && opt.day ? names.pl.monthsOf[m] : N.months[m];
        if (opt.month === "short") return pl ? names.pl.short[m] : names.en.months[m].slice(0, 3);
        if (opt.month === "narrow") return N.months[m][0].toUpperCase();
        return opt.month === "2-digit" || (pl && opt.day && opt.year) ? two(m + 1) : String(m + 1);
      };
      const yearText = () => opt.year === "2-digit" ? two(get.year % 100) : String(get.year);
      const dayText = () => opt.day === "2-digit" || (pl && opt.month && /^(numeric|2-digit)$/.test(opt.month) && opt.year) ? two(get.day) : String(get.day);
      const hasDate = opt.year || opt.month || opt.day || opt.weekday;
      if (opt.weekday) {
        const w = pl ? (opt.weekday === "long" ? names.pl.weekdays : names.pl.shortDays)[get.weekday] : opt.weekday === "long" ? N.weekdays[get.weekday] : N.weekdays[get.weekday].slice(0, 3);
        push("weekday", opt.weekday === "narrow" ? w[0].toUpperCase() : w);
        if (opt.year || opt.month || opt.day) lit(", ");
      }
      const textMonth = opt.month && !/^(numeric|2-digit)$/.test(opt.month);
      if (opt.year || opt.month || opt.day) {
        if (textMonth) {
          if (pl || l !== "en") {
            if (opt.day) { push("day", dayText()); lit(" "); }
            push("month", monthText());
            if (opt.year) { lit(" "); push("year", yearText()); }
          } else {
            push("month", monthText());
            if (opt.day) { lit(" "); push("day", dayText()); }
            if (opt.year) { lit(opt.day ? ", " : " "); push("year", yearText()); }
          }
        } else {
          const order = l === "en" && o.locale !== "en-GB" ? ["month", "day", "year"] : ["ja", "zh", "ko", "hu", "lt", "sv"].includes(l) ? ["year", "month", "day"] : ["day", "month", "year"];
          const sepText = l === "en" || ["ja", "zh"].includes(l) ? "/" : ["sv", "lt"].includes(l) ? "-" : ".";
          let first = true;
          for (const f of order) {
            if (!opt[f]) continue;
            if (!first) lit(sepText);
            first = false;
            push(f, f === "year" ? yearText() : f === "month" ? monthText() : dayText());
          }
        }
      }
      if (opt.hour !== undefined || opt.minute !== undefined || opt.second !== undefined) {
        if (hasDate) lit(pl ? ", " : ", ");
        const h12 = o.hourCycle === "h12";
        if (opt.hour !== undefined) {
          let h = get.hour;
          if (h12) h = h % 12 || 12;
          push("hour", opt.hour === "2-digit" || (!h12 && pl) ? two(h) : String(h));
        }
        if (opt.minute !== undefined) { if (opt.hour !== undefined) lit(":"); push("minute", opt.hour !== undefined || opt.minute === "2-digit" ? two(get.minute) : get.minute); }
        if (opt.second !== undefined) { lit(":"); push("second", two(get.second)); }
        if (opt.fractionalSecondDigits) { lit(pl ? "," : "."); push("fractionalSecond", String(get.ms).padStart(3, "0").slice(0, opt.fractionalSecondDigits)); }
        if (h12 && opt.hour !== undefined) { lit(" "); push("dayPeriod", get.hour < 12 ? "AM" : "PM"); }
      }
      if (opt.timeZoneName) { lit(" "); push("timeZoneName", o.timeZone === "UTC" ? "UTC" : offsetName(offset)); }
      return parts;
    }
    formatRange(a, b) { return this.format(a) + " – " + this.format(b); }
    formatRangeToParts(a, b) { return [...this.formatToParts(a), { type: "literal", value: " – " }, ...this.formatToParts(b)]; }
  }
  tagged(DateTimeFormat, "DateTimeFormat");

  class Collator {
    constructor(locales, options) {
      options = toOptions(options);
      const usage = option(options, "usage", ["sort", "search"], "sort");
      const sensitivity = option(options, "sensitivity", ["base", "accent", "case", "variant"], "variant");
      this._o = { locale: pickLocale(locales), usage, sensitivity, ignorePunctuation: !!options.ignorePunctuation, collation: "default",
        numeric: !!options.numeric, caseFirst: option(options, "caseFirst", ["upper", "lower", "false"], "false") };
    }
    get compare() {
      const o = this._o;
      const key = s => {
        s = String(s);
        if (o.ignorePunctuation) s = s.replace(/[\p{P}\s]/gu, "");
        if (o.sensitivity === "base" || o.sensitivity === "accent") s = s.toLowerCase();
        if (o.sensitivity === "base" || o.sensitivity === "case") s = s.normalize("NFD").replace(/\p{M}/gu, "");
        return s;
      };
      return (a, b) => {
        a = key(a); b = key(b);
        if (o.numeric) {
          const ra = a.split(/(\d+)/), rb = b.split(/(\d+)/);
          for (let i = 0; i < Math.min(ra.length, rb.length); ++i) {
            if (ra[i] === rb[i]) continue;
            if (i % 2) return Math.sign(Number(ra[i]) - Number(rb[i])) || (ra[i] < rb[i] ? -1 : 1);
            return ra[i].localeCompare(rb[i]);
          }
          return Math.sign(ra.length - rb.length);
        }
        return a.localeCompare(b);
      };
    }
    resolvedOptions() { return { ...this._o }; }
  }
  tagged(Collator, "Collator");

  function pluralCategory(locale, n, type) {
    const l = language(locale), integer = Number.isInteger(n), abs = Math.abs(n);
    if (type === "ordinal") {
      if (l !== "en") return "other";
      const t = abs % 10, h = abs % 100;
      return t === 1 && h !== 11 ? "one" : t === 2 && h !== 12 ? "two" : t === 3 && h !== 13 ? "few" : "other";
    }
    if (l === "pl") {
      if (!integer) return "other";
      if (abs === 1) return "one";
      const t = abs % 10, h = abs % 100;
      return t >= 2 && t <= 4 && (h < 12 || h > 14) ? "few" : "many";
    }
    if (["ru", "uk"].includes(l)) {
      if (!integer) return "other";
      const t = abs % 10, h = abs % 100;
      return t === 1 && h !== 11 ? "one" : t >= 2 && t <= 4 && (h < 12 || h > 14) ? "few" : "many";
    }
    if (["cs", "sk"].includes(l)) return !integer ? "many" : abs === 1 ? "one" : abs >= 2 && abs <= 4 ? "few" : "other";
    if (["ja", "zh", "ko", "th", "vi", "id"].includes(l)) return "other";
    if (l === "fr") return abs < 2 ? "one" : "other";
    return abs === 1 && integer ? "one" : "other";
  }
  const pluralCategories = locale => {
    const l = language(locale);
    return l === "pl" || l === "ru" || l === "uk" ? ["few", "many", "one", "other"] : ["cs", "sk"].includes(l) ? ["few", "many", "one", "other"]
      : ["ja", "zh", "ko", "th", "vi", "id"].includes(l) ? ["other"] : ["one", "other"];
  };
  class PluralRules {
    constructor(locales, options) {
      options = toOptions(options);
      const locale = pickLocale(locales);
      const type = option(options, "type", ["cardinal", "ordinal"], "cardinal");
      this._o = { locale, type, minimumIntegerDigits: 1, minimumFractionDigits: 0, maximumFractionDigits: 3,
        pluralCategories: type === "ordinal" && language(locale) === "en" ? ["few", "one", "two", "other"] : type === "ordinal" ? ["other"] : pluralCategories(locale),
        roundingIncrement: 1, roundingMode: "halfExpand", roundingPriority: "auto", trailingZeroDisplay: "auto" };
    }
    select(n) { return pluralCategory(this._o.locale, Number(n), this._o.type); }
    selectRange(a, b) { return this.select(b); }
    resolvedOptions() { return { ...this._o, pluralCategories: [...this._o.pluralCategories] }; }
  }
  tagged(PluralRules, "PluralRules");

  const units = ["year", "quarter", "month", "week", "day", "hour", "minute", "second"];
  const polishUnits = {
    year: ["rok", "lata", "lat", "roku"], quarter: ["kwartał", "kwartały", "kwartałów", "kwartału"],
    month: ["miesiąc", "miesiące", "miesięcy", "miesiąca"], week: ["tydzień", "tygodnie", "tygodni", "tygodnia"],
    day: ["dzień", "dni", "dni", "dnia"], hour: ["godzinę", "godziny", "godzin", "godziny"],
    minute: ["minutę", "minuty", "minut", "minuty"], second: ["sekundę", "sekundy", "sekund", "sekundy"],
  };
  class RelativeTimeFormat {
    constructor(locales, options) {
      options = toOptions(options);
      this._o = { locale: pickLocale(locales), style: option(options, "style", ["long", "short", "narrow"], "long"),
        numeric: option(options, "numeric", ["always", "auto"], "always"), numberingSystem: "latn" };
    }
    format(value, unit) { return partsText(this.formatToParts(value, unit)); }
    formatToParts(value, unit) {
      value = Number(value);
      if (!isFinite(value)) throw new RangeError("Invalid value");
      unit = String(unit).replace(/s$/, "");
      if (!units.includes(unit)) throw new RangeError(`Invalid unit argument for format() '${unit}'`);
      const o = this._o, pl = polish(o.locale), abs = Math.abs(value), past = value < 0 || Object.is(value, -0);
      if (o.numeric === "auto" && Number.isInteger(value) && abs <= 1) {
        const words = pl ? { day: ["wczoraj", "dzisiaj", "jutro"], year: ["w zeszłym roku", "w tym roku", "w przyszłym roku"], month: ["w zeszłym miesiącu", "w tym miesiącu", "w przyszłym miesiącu"], week: ["w zeszłym tygodniu", "w tym tygodniu", "w przyszłym tygodniu"] }
          : { day: ["yesterday", "today", "tomorrow"], year: ["last year", "this year", "next year"], month: ["last month", "this month", "next month"], week: ["last week", "this week", "next week"], quarter: ["last quarter", "this quarter", "next quarter"] };
        if (words[unit]) return [{ type: "literal", value: words[unit][value === 0 ? 1 : value < 0 ? 0 : 2] }];
        if (value === 0 && ["second", "minute", "hour"].includes(unit)) return [{ type: "literal", value: pl ? (unit === "second" ? "teraz" : unit === "minute" ? "ta minuta" : "ta godzina") : unit === "second" ? "now" : "this " + unit }];
      }
      const number = new NumberFormat(o.locale).formatToParts(abs).map(p => ({ ...p, unit }));
      let word;
      if (pl) {
        const c = pluralCategory(o.locale, abs, "cardinal");
        word = polishUnits[unit][c === "one" ? 0 : c === "few" ? 1 : c === "many" ? 2 : 3];
        if (c === "one" && unit === "year" && past) word = "rok";
        return past ? [...number, { type: "literal", value: " " + word + " temu" }] : [{ type: "literal", value: "za " }, ...number, { type: "literal", value: " " + word }];
      }
      word = abs === 1 ? unit : unit + "s";
      return past ? [...number, { type: "literal", value: " " + word + " ago" }] : [{ type: "literal", value: "in " }, ...number, { type: "literal", value: " " + word }];
    }
    resolvedOptions() { return { ...this._o }; }
  }
  tagged(RelativeTimeFormat, "RelativeTimeFormat");

  class ListFormat {
    constructor(locales, options) {
      options = toOptions(options);
      this._o = { locale: pickLocale(locales), type: option(options, "type", ["conjunction", "disjunction", "unit"], "conjunction"),
        style: option(options, "style", ["long", "short", "narrow"], "long") };
    }
    format(list) { return partsText(this.formatToParts(list)); }
    formatToParts(list) {
      const items = Array.from(list ?? [], v => { if (typeof v !== "string") throw new TypeError("Iterable yielded " + v + " which is not a string"); return v; });
      const o = this._o, pl = polish(o.locale);
      const last = o.type === "unit" ? (o.style === "narrow" ? " " : ", ") : o.type === "disjunction" ? (pl ? " lub " : " or ") : pl ? " i " : o.style === "long" ? (items.length > 2 ? ", and " : " and ") : (items.length > 2 ? ", & " : " & ");
      const parts = [];
      items.forEach((v, i) => {
        if (i) parts.push({ type: "literal", value: i === items.length - 1 ? last : o.type === "unit" && o.style === "narrow" ? " " : ", " });
        parts.push({ type: "element", value: v });
      });
      return parts;
    }
    resolvedOptions() { return { ...this._o }; }
  }
  tagged(ListFormat, "ListFormat");

  class Locale {
    constructor(tag, options) {
      if (tag === undefined) throw new TypeError("First argument to Intl.Locale constructor can't be empty or missing");
      const text = canonicalTag(tag instanceof Locale ? tag.toString() : tag);
      const parts = text.split("-");
      this._language = parts[0];
      this._script = parts.find((p, i) => i && p.length === 4 && /^[A-Z][a-z]{3}$/.test(p));
      this._region = parts.find((p, i) => i && (/^[A-Z]{2}$/.test(p) || /^\d{3}$/.test(p)));
      options = toOptions(options);
      if (options.language !== undefined) this._language = String(options.language).toLowerCase();
      if (options.region !== undefined) this._region = String(options.region).toUpperCase();
      if (options.script !== undefined) this._script = String(options.script);
    }
    get language() { return this._language; }
    get script() { return this._script; }
    get region() { return this._region; }
    get baseName() { return [this._language, this._script, this._region].filter(Boolean).join("-"); }
    get calendar() { return undefined; }
    get numberingSystem() { return undefined; }
    get hourCycle() { return undefined; }
    toString() { return this.baseName; }
    maximize() { return new Locale(this.baseName); }
    minimize() { return new Locale(this._language); }
    getWeekInfo() { return { firstDay: this._language === "en" ? 7 : 1, weekend: [6, 7], minimalDays: this._language === "en" ? 1 : 4 }; }
  }
  Object.defineProperty(Locale.prototype, Symbol.toStringTag, { value: "Intl.Locale", configurable: true });

  class Segmenter {
    constructor(locales, options) {
      options = toOptions(options);
      this._o = { locale: pickLocale(locales), granularity: option(options, "granularity", ["grapheme", "word", "sentence"], "grapheme") };
    }
    segment(input) {
      input = String(input);
      const g = this._o.granularity;
      const pattern = g === "grapheme" ? /\P{M}\p{M}*(?:‍\P{M}\p{M}*)*|\p{M}+/gsu
        : g === "word" ? /[\p{L}\p{N}_'’]+|\s+|[^\p{L}\p{N}_'’\s]/gu : /[^.!?]*(?:[.!?]+\s*|$)/gu;
      const list = [];
      for (const m of input.matchAll(pattern)) {
        if (!m[0]) continue;
        const s = { segment: m[0], index: m.index, input };
        if (g === "word") s.isWordLike = /[\p{L}\p{N}]/u.test(m[0]);
        list.push(s);
      }
      const segments = {
        containing(i = 0) { i = Number(i); return list.find(s => i >= s.index && i < s.index + s.segment.length); },
        [Symbol.iterator]() { return list[Symbol.iterator](); },
      };
      return segments;
    }
    resolvedOptions() { return { ...this._o }; }
  }
  tagged(Segmenter, "Segmenter");

  class DisplayNames {
    constructor(locales, options) {
      options = toOptions(options);
      if (options.type === undefined) throw new TypeError("Required option 'type' is missing");
      this._o = { locale: pickLocale(locales), style: option(options, "style", ["long", "short", "narrow"], "long"),
        type: option(options, "type", ["language", "region", "script", "currency", "calendar", "dateTimeField"]),
        fallback: option(options, "fallback", ["code", "none"], "code") };
    }
    of(code) {
      code = String(code);
      const pl = polish(this._o.locale);
      const known = this._o.type === "language" ? (pl ? { en: "angielski", pl: "polski", de: "niemiecki", fr: "francuski" } : { en: "English", pl: "Polish", de: "German", fr: "French" })
        : this._o.type === "region" ? (pl ? { PL: "Polska", US: "Stany Zjednoczone", GB: "Wielka Brytania", DE: "Niemcy" } : { PL: "Poland", US: "United States", GB: "United Kingdom", DE: "Germany" }) : {};
      return known[code] ?? (this._o.fallback === "code" ? code : undefined);
    }
    resolvedOptions() { return { ...this._o }; }
  }
  tagged(DisplayNames, "DisplayNames");

  // Collator, DateTimeFormat and NumberFormat may be called without new, as functions
  function callable(cls) {
    const f = function (locales, options) { return Reflect.construct(cls, [locales, options], new.target || f); };
    Object.defineProperty(f, "name", { value: cls.name });
    f.prototype = cls.prototype;
    Object.defineProperty(cls.prototype, "constructor", { value: f, writable: true, configurable: true });
    Object.defineProperty(f, "supportedLocalesOf", { value: supportedLocalesOf, writable: true, configurable: true });
    Object.defineProperty(f, "length", { value: 0 });
    return f;
  }
  const Intl = {
    getCanonicalLocales,
    supportedValuesOf(key) {
      const lists = { calendar: ["gregory"], collation: ["default"], currency: Object.keys(currencySymbols).sort(), numberingSystem: ["latn"],
        timeZone: ["UTC"], unit: ["byte", "day", "hour", "kilobyte", "megabyte", "minute", "month", "percent", "second", "week", "year"] };
      if (!lists[key]) throw new RangeError(`Invalid key : ${key}`);
      return [...lists[key]];
    },
    Collator: callable(Collator), DateTimeFormat: callable(DateTimeFormat), DisplayNames, ListFormat, Locale,
    NumberFormat: callable(NumberFormat), PluralRules, RelativeTimeFormat, Segmenter,
  };
  for (const k of Object.keys(Intl)) Object.defineProperty(Intl, k, { enumerable: false });
  Object.defineProperty(Intl, Symbol.toStringTag, { value: "Intl", configurable: true });
  return Intl;
})();
