module;

#include <cmath>
#include <cstdio>
#include <cctype>
#include <string>
#include <vector>
#include <algorithm>
#include <iterator>

#include <managed.hpp>
#include <dbg.hpp>
#include <typeinfo> // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis

export module Rev.Element.Text;

import Rev.Core.Probe; // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis

import Rev.Appearance;
import Rev.Element.Event;
import Rev.Element.Box;

import Rev.Core.Pos;
import Rev.Core.Rect;
import Rev.Core.Resource;
import Rev.Core.Observable;
import Rev.Core.Font;
import Rev.Core.FontAtlas;

import Rev.Primitive.Text;
import Rev.Primitive.Lines;
export namespace Rev::Element {

    namespace TextStyles {
        
        Style TextDefaults = {
            .text = {
                .font = File("Rev/resources/Fonts/Arial/Arial.ttf"),
                .color = rgba(0, 0, 0, 1),
                .size = 12_px,
            }
        };
    };

    using namespace TextStyles;

    struct Text : public Box {

        Primitives::Text* text = nullptr;
        Primitives::Lines* line = nullptr;

        Observable<std::string> content;
        Observable<bool> editable;
        Observable<bool> selectable;

        // Inline runs: each dresses the next `length` bytes of content in its own style,
        // laid over the Text's style. Content past the last run keeps the Text's own look.
        //
        //     text->content = "set once, read often";
        //     text->runs = { { 4 }, { 4, &Bold } };    // "set " plain, "once" bold, the rest plain
        //
        // Runs share one line flow: words wrap across them and every run sits on the line's baseline.
        struct Run {
            size_t length = 0;          // UTF-8 bytes of content
            Style* style = nullptr;     // laid over the Text's style; nullptr is the Text's own look

            bool operator==(const Run& other) const { return length == other.length && style == other.style; }
        };

        Observable<std::vector<Run>> runs;

        // The runs read onto strContent: neighbours always differ in style, and together they cover it.
        struct Span {
            size_t start = 0, end = 0;              // [start, end) in strContent
            Style* style = nullptr;                 // nullptr is the Text's own look
            Font* font = nullptr;                   // what its glyphs measure with
            Primitives::Text* text = nullptr;       // what draws them
        };

        std::vector<Span> spans;

        // One primitive per run style, one draw call each; the Text's own look draws with `text`.
        struct Look {
            Style* style = nullptr;
            Primitives::Text* text = nullptr;
        };

        std::vector<Look> looks;

        // A wrapped line: the stretch of strContent it holds, its box, and where its baseline sits.
        struct Line {
            std::string content;        // content[k] is strContent[start + k]
            size_t start = 0, end = 0;
            Core::Rect rect;            // w is the advance sum; h is the tallest look's line height
            float ascent = 0;           // top to baseline: the tallest look's ascent
        };

        std::vector<Line> lines;        // laid out by layoutText
        std::vector<float> advances;    // the advance of each strContent byte, as laid out with lines

        // On first focus, select all (runs after mouseDown on the same click and overrides it).
        bool selectAllOnFocus = false;

        std::string strContent;
        float fontSize = 12.0f;
        Font* font = nullptr;

        float width = 0, height = 0;
        float minWidth = 0, minHeight = 0;
        float maxWidth = 0, maxHeight = 0;
        // Retain wrapping and glyph geometry across unrelated redraws (video,
        // telemetry, hover elsewhere). Each cache has independent input keys.
        bool layoutCached = false, glyphsCached = false;
        std::string layoutContent;
        Font* layoutFont = nullptr;
        std::vector<Run> layoutRuns;
        float layoutWidth = 0, glyphScale = 0, glyphFontSize = 0;
        float glyphPadLeft = 0, glyphPadTop = 0;
        Wrap layoutWrap = Wrap::False;
        uint64_t layoutRevision = 0, glyphLayoutRevision = 0;
        Core::RevisionObserver glyphStyleObserver;
        Rect glyphRect;
        int glyphCursor = 0, glyphSelectStart = 0, glyphSelectEnd = 0;
        bool glyphEditable = false;
        // Paint inputs last written to the primitives (transitions move them without a style revision).
        Core::Color paintColor;
        float paintOpacity = -1;
        // resolveStyle defaulted size.width to Grow (wrapping text, no author width).
        bool widthGrowDefault = false;

        // Create
        Text(Element* parent, std::string content = "Hello World", StyleList styles = {}) : Box(parent, styles, "Text") {

            text = new Primitives::Text(shared->canvas);
            line = new Primitives::Lines(shared->canvas);

            this->styles.prepend(&TextStyles::TextDefaults);
            this->content = content;
        }

        // Destroy
        ~Text() {

            delete text;
            delete line;

            for (Look& look : looks) {
                delete look.text;
            }
        }

        // Managing content
        //--------------------------------------------------

        // Set content as a value
        void addContent(float val, int digits = 4) {

            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "%.*f", 10, val);

            size_t count = 0;
            size_t point = 0;

            for (char& c : buffer) {
                
                if (c != '.') { count += 1; }
                else if (count ==  digits) { c = '\0'; break; }

                if (count > digits) { c = '\0'; break; }
            }

            content += buffer;
        }

        // Set content as a string
        void addContent(std::string value) {
            this->content = this->content.get() + std::move(value);
        }

        void setContent(std::string value) {
            this->content = std::move(value);
        }

        void setContent(float val, int digits = 4) {

            content = "";
            addContent(val, digits);
        }

        void insertAt(int pos, const std::string& toInsert) {
    
            // Read the current string out of the observable
            std::string str = content;
        
            // Clamp position (safety)
            pos = std::clamp(pos, 0, (int)str.size());
            str.insert(pos, toInsert);
        
            content = str;

            setCursorPos(cursor + (int)toInsert.size());
            selectEnd = selectAnchor = cursor;
        }

        void replaceAt(int posStart, int posEnd, const std::string& toInsert) {
    
            // Canonical ordering
            int left = std::min(posStart, posEnd);
            int right = std::max(posStart, posEnd);
        
            std::string str = content;
            int len = (int)str.size();
        
            // Clamp boundaries
            left = std::clamp(left, 0, len);
            right = std::clamp(right, 0, len);
        
            // Erase the range
            str.erase(left, right - left);
        
            // Insert new text
            str.insert(left, toInsert);
        
            // Update observable string
            content = str;
        
            // Update cursor position: at end of inserted text
            cursor = left + (int)toInsert.size();
        
            // Clear selection
            selectAnchor = cursor;
            selectEnd = cursor;
        }

        void deleteAt(int pos, int n) {

            // Nothing to delete
            if (n == 0) return;
        
            std::string str = content;
        
            int len = (int)str.size();
            if (len == 0) return;
        
            // Clamp pos inside string
            pos = std::clamp(pos, 0, len);
        
            int start = pos;
            int count = n;
        
            if (n < 0) {
                // Backspace-style deletion
                // delete characters BEFORE pos
                count = -n;
                start = pos - count;
            }
        
            // Clamp start and count to string boundaries
            start = std::clamp(start, 0, len);
            count = std::min(count, len - start);
        
            // Skip if nothing survives the clamps
            if (count <= 0) return;
        
            // Perform erase
            str.erase(start, count);
        
            // Write back
            content = str;
        
            // Update cursor position
            if (n < 0) {
                // Backspace → cursor moves backward
                cursor = start;
            }
            
            else {
                // Forward delete → cursor stays at pos (or nearest)
                cursor = std::clamp(pos, 0, (int)str.size());
            }
        }
        

        // Managing input
        //--------------------------------------------------

        int cursor = 0;
        int selectAnchor = 0, selectEnd = 0;

        void setCursorPos(int newCursor) {
            cursor = std::clamp(newCursor, 0, (int)strContent.size() + 1);
        }

        void selectAll() {

            int len = (int)content.get().size();

            selectAnchor = 0;
            selectEnd = len;

            if (editable) {
                cursor = len;
            }
        }

        int getCursorPosOnLine(Line& line, float x) {

            if (!font) {
                return line.start;
            }

            float left = line.rect.x;

            if (x <= left) {
                return line.start;
            }

            int idx = line.start;

            for (size_t k = 0; k < line.content.size(); k++) {

                float right = left + advances[idx];

                if (x <= right) {

                    float distLeft = x - left;
                    float distRight = right - x;

                    return distLeft < distRight ? idx : idx + 1;
                }

                left = right;
                idx += 1;
            }

            return line.end + 1;
        }

        Line* nearestLineByY(float y) {

            if (lines.empty()) {
                return nullptr;
            }

            Line* nearest = &lines.front();
            float best = std::abs(
                y - (nearest->rect.y + nearest->rect.h * 0.5f)
            );

            for (Line& line : lines) {

                float mid = line.rect.y + line.rect.h * 0.5f;
                float dist = std::abs(y - mid);

                if (dist < best) {
                    best = dist;
                    nearest = &line;
                }
            }

            return nearest;
        }

        int getCursorPos(Core::Pos pos) {

            int len = (int)strContent.size();

            if (lines.empty()) {
                return std::clamp(0, 0, len);
            }

            Line& first = lines.front();
            Line& last = lines.back();

            float top = first.rect.y;
            float bottom = last.rect.y + last.rect.h;

            if (pos.y < top) {
                return std::clamp(getCursorPosOnLine(first, pos.x), 0, len);
            }

            if (pos.y >= bottom) {
                return std::clamp(getCursorPosOnLine(last, pos.x), 0, len);
            }

            for (Line& line : lines) {

                if (line.rect.y > pos.y) { continue; }
                if (line.rect.y + line.rect.h < pos.y) { continue; }

                return std::clamp(getCursorPosOnLine(line, pos.x), 0, len);
            }

            Line* nearest = nearestLineByY(pos.y);

            if (!nearest) {
                return 0;
            }

            return std::clamp(getCursorPosOnLine(*nearest, pos.x), 0, len);
        }

        static bool isWordChar(unsigned char c) {
            return std::isalnum(c) != 0 || c == '_';
        }

        void selectWordAt(Pos pos) {

            std::string str = content;
            int len = (int)str.size();
            int idx = getCursorPos(pos);

            idx = std::clamp(idx, 0, len);

            int start = idx;
            int end = idx;

            auto expandFrom = [&](int at) {

                int s = at;
                int e = at;

                if (at < len && isWordChar((unsigned char)str[at])) {
                    while (s > 0 && isWordChar((unsigned char)str[s - 1])) { s--; }
                    while (e < len && isWordChar((unsigned char)str[e])) { e++; }
                }

                return std::pair<int, int>{ s, e };
            };

            if (idx < len && isWordChar((unsigned char)str[idx])) {
                auto range = expandFrom(idx);
                start = range.first;
                end = range.second;
            }

            else if (idx > 0 && isWordChar((unsigned char)str[idx - 1])) {
                auto range = expandFrom(idx - 1);
                start = range.first;
                end = range.second;
            }

            selectAnchor = start;
            selectEnd = end;

            if (editable) {
                cursor = end;
            }
        }

        void gainFocus(Event& e) override {

            bool wasFocused = targetFlags.focus;

            Box::gainFocus(e);

            // Register as the focused editable so view-level key handlers defer.
            if (editable && shared) {
                shared->focusedText = this;
                if (!wasFocused) { primitivesRev.inc(); }
            }

            if (selectAllOnFocus && !wasFocused) {
                selectAll();
                refresh(e);
            }
        }

        void loseFocus(Event& e) override {

            bool wasFocused = targetFlags.focus;

            Box::loseFocus(e);

            if (editable && wasFocused) { primitivesRev.inc(); }

            if (shared && shared->focusedText == this) {
                shared->focusedText = nullptr;
            }
        }

        void mouseDown(Event& e) override {

            // If none apply, skip
            if (!(editable || selectable)) { return Box::mouseDown(e); }

            if (e.mouse.lb.isDoubleClick()) {
                selectWordAt(e.mouse.pos);
                this->refresh(e);
                Box::mouseDown(e);
                return;
            }

            // If we can select (or edit), modify select region
            if (selectable || editable) {
                if (e.keyboard.shift) { selectEnd = this->getCursorPos(e.mouse.pos); }
                else { selectEnd = selectAnchor = this->getCursorPos(e.mouse.pos); }
            }

            // If we can edit, move the cursor also
            if (editable) {
                cursor = selectEnd;
            }

            this->refresh(e);
            Box::mouseDown(e);
        }

        void mouseDrag(Event& e) override {

            // If none apply, skip
            if (!(editable || selectable)) { return Box::mouseDrag(e); }

            // If we can select (or edit), modify select region
            if (selectable || editable) {
                selectEnd = this->getCursorPos(e.mouse.pos);
            }

            // If we can edit, move the cursor also
            if (editable) {
                cursor = selectEnd;
            }

            this->refresh(e);
            Box::mouseDrag(e);
        }

        void keyDown(Event& e) override {

            // Ctrl+A selects all. Lives here (not in TextInput) because Text owns
            // the selection model; works for any selectable or editable text.
            if (e.keyboard.ctrl && e.keyboard.key == "a" && (editable || selectable)) {
                selectAll();
                e.propagate = false;
                this->refresh(e);
                return Box::keyDown(e);
            }

            // All keyboard interactions require edit ability
            if (!editable) { return Box::keyDown(e); }

            // Avoid ugly long names
            bool left = e.keyboard.arrows.left; bool right = e.keyboard.arrows.right;
            bool up = e.keyboard.arrows.up; bool down = e.keyboard.arrows.down;

            // If any arrow key, move the cursor
            if (left || right || up || down) {

                if (left) { cursor -= 1; }
                else if (right) { cursor += 1; }

                if (e.keyboard.shift) { selectEnd = cursor; }
                else { selectAnchor = selectEnd = cursor; }
            }

            // Delete back or forward
            if (selectEnd == selectAnchor) {
                if (e.keyboard.backspace) { this->deleteAt(cursor, -1); }
                if (e.keyboard.del) { this->deleteAt(cursor, +1); }    
            }

            // Replace in region
            else {
                if (e.keyboard.backspace) { this->replaceAt(selectAnchor, selectEnd, ""); }
                if (e.keyboard.del) { this->replaceAt(selectAnchor, selectEnd, ""); }
            }

            this->refresh(e);
            Box::keyDown(e);
        }

        void textInput(Event& e) override {

            // Interactions require editable
            if (!editable) { return Box::textInput(e); }

            // Ignore backspace (handled in keyDown)
            if (e.keyboard.input == "\b") { return Box::textInput(e); }

            // If just cursor, insert. If range, replace
            if (selectEnd == selectAnchor) { this->insertAt(cursor, e.keyboard.input); }
            else { this->replaceAt(selectAnchor, selectEnd, e.keyboard.input); }

            this->refresh(e);
            Box::textInput(e);
        }

        // Compute style/primitive/etc
        //--------------------------------------------------

        void computeStyle(Event& e) override {

            // Recompute style only if either of these changed
            bool contentChanged = content.changed();
            bool editableChanged = editable.changed(), selectableChanged = selectable.changed();
            bool runsChanged = runs.changed();
            if (contentChanged || editableChanged || selectableChanged || runsChanged) {
                this->dirty.style = true;
            }
            // A content change is judged in resolveStyle: re-lined in place when the
            // outputs the parent reads (min, max, height) are unchanged, else layoutDirty.

            Box::computeStyle(e);
        }

        // Resolve style (requires measuring text)
        //--------------------------------------------------

        void resolveStyle(Event& e) override {

            // Take back last frame's Grow default before the base diffs old against
            // new, so an unchanged Text does not read as a size change.
            if (widthGrowDefault) { resolved.style.size.width = Dist(); }

            Box::resolveStyle(e);

            // Wrapping text fills the width its parent grants (capped at its unwrapped
            // width) and wraps to it. An explicit width is kept.
            widthGrowDefault = !resolved.style.size.width && resolved.style.text.wrap != Wrap::False;
            if (widthGrowDefault) { resolved.style.size.width = Grow(); }

            // Decode UTF-8 once: ASCII bytes pass through; a non-ASCII codepoint becomes its
            // Font slot byte (128 + its place in Font::Codepoints), or slot 128 (the box) if absent.
            // Each run's end is read onto strContent on the way; an end inside a codepoint moves past it.
            const std::string& utf8 = content.get();
            const std::vector<Run>& given = runs.get();
            std::vector<size_t> runEnds;
            size_t run = 0;
            size_t runByteEnd = given.empty() ? 0 : given[0].length;
            strContent.clear();
            for (size_t i = 0; i < utf8.size(); i++) {
                while (run < given.size() && runByteEnd <= i) {
                    runEnds.push_back(strContent.size());
                    run++;
                    if (run < given.size()) { runByteEnd += given[run].length; }
                }
                const unsigned char lead = static_cast<unsigned char>(utf8[i]);
                if (lead < 128U) {
                    strContent += static_cast<char>(lead);
                    continue;
                }
                char32_t codepoint = lead >= 0xF0U ? (lead & 0x07U) : lead >= 0xE0U ? (lead & 0x0FU) : (lead & 0x1FU);
                while (i + 1 < utf8.size() && (static_cast<unsigned char>(utf8[i + 1]) & 0xC0U) == 0x80U) {
                    i++;
                    codepoint = (codepoint << 6) | (static_cast<unsigned char>(utf8[i]) & 0x3FU);
                }
                size_t slot = 128;
                for (size_t k = 0; k < std::size(Font::Codepoints); k++) {
                    if (Font::Codepoints[k] == codepoint) { slot = 128 + k; break; }
                }
                strContent += static_cast<char>(slot);
            }
            while (run < given.size()) {
                runEnds.push_back(strContent.size());
                run++;
            }
            fontSize = resolved.style.text.size.val;
            if (!fontSize) { fontSize = 12.0f; }

            Core::Resource fontResource = resolved.style.text.font;
            if (!fontResource.data) { fontResource = File("Rev/resources/Fonts/Arial/Arial.ttf"); }

            font = text->fontAtlas->get(fontResource, fontSize, shared->canvas->details.scale);

            text->fontResource = fontResource;
            text->font         = font;
            text->fontSize     = fontSize;
            text->content = strContent;

            // Read the runs onto strContent as spans. The last pass (run == given.size()) is the
            // remainder in the Text's own look. Empty runs drop out; neighbours of one style join.
            spans.clear();
            size_t spanStart = 0;
            for (run = 0; run <= given.size(); run++) {
                bool remainder = run == given.size();
                Style* style = remainder ? nullptr : given[run].style;
                size_t end = remainder ? strContent.size() : runEnds[run];
                if (end <= spanStart) { continue; }
                if (!spans.empty() && spans.back().style == style) { spans.back().end = end; }
                else { spans.push_back({ .start = spanStart, .end = end, .style = style }); }
                spanStart = end;
            }
            if (spans.empty()) { spans.push_back({ .start = 0, .end = 0 }); }

            // Each span's look: the Text's own font, or its run's style laid over the Text's.
            for (Span& span : spans) {

                if (!span.style) {
                    span.font = font;
                    span.text = text;
                    continue;
                }

                TextStyle look = resolved.style.text;
                look.apply(span.style->text);

                float lookSize = look.size.val;
                if (!lookSize) { lookSize = 12.0f; }
                Core::Resource lookResource = look.font;
                if (!lookResource.data) { lookResource = File("Rev/resources/Fonts/Arial/Arial.ttf"); }

                span.font = text->fontAtlas->get(lookResource, lookSize, shared->canvas->details.scale);
                span.text = nullptr;
                for (Look& known : looks) {
                    if (known.style == span.style) { span.text = known.text; break; }
                }
                if (!span.text) {
                    span.text = new Primitives::Text(shared->canvas);
                    looks.push_back({ .style = span.style, .text = span.text });
                }

                span.text->fontResource = lookResource;
                span.text->font = span.font;
                span.text->fontSize = lookSize;
                span.text->content = strContent;
            }

            // A style no run uses any more has nothing to draw: let its primitive go.
            for (size_t k = looks.size(); k-- > 0;) {
                bool used = false;
                for (Span& span : spans) {
                    if (span.style == looks[k].style) { used = true; break; }
                }
                if (!used) {
                    delete looks[k].text;
                    looks.erase(looks.begin() + k);
                }
            }

            // Content-driven minima live outside resolved.style, so a text edit
            // slips past the style-diff gate; raise the flag when they move.
            float prevMinContentWidth = resolved.minContentWidth;
            float prevMinContentHeight = resolved.minContentHeight;
            float prevMaxWidth = maxWidth;

            this->measureText();

            float minPaddingWidth = resolved.getMinPadding(Axis::Horizontal, Dist::Type::Abs);
            float minPaddingHeight = resolved.getMinPadding(Axis::Vertical, Dist::Type::Abs);

            resolved.minContentWidth = minWidth + minPaddingWidth;
            resolved.minContentHeight = minHeight + minPaddingHeight;

            if (shared && (
                resolved.minContentWidth != prevMinContentWidth ||
                resolved.minContentHeight != prevMinContentHeight
            )) {
                shared->layoutDirty = true;
                Probe::layoutDirty(Probe::Site::TextMinContent); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis
            }

            // A content edit (new words, or new runs over them). The parent reads only min,
            // max and the height at the granted width (computeLayout). If all three hold at
            // the same wrap width, re-line in place at the existing rect; otherwise relayout the window.
            if (shared && (layoutContent != strContent || layoutRuns != given)) {

                float wrapWidth = resolved.innerWidth > 0.0f ? resolved.innerWidth : resolved.max.innerWidth;
                bool local = !shared->layoutDirty && layoutCached && layoutFont == font &&
                    layoutWidth == wrapWidth && layoutWrap == resolved.style.text.wrap && maxWidth == prevMaxWidth;

                if (local) {
                    float prevHeight = height;
                    this->layoutText(wrapWidth);
                    layoutContent = strContent; layoutRuns = given; ++layoutRevision;
                    local = height == prevHeight;
                }

                if (local) { Probe::textLocal(); } // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis
                else {
                    shared->layoutDirty = true;
                    Probe::layoutDirty(Probe::Site::TextContent, name, typeid(*this).name()); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis
                }
            }

            // If we can edit or select, use text cursor
            if (editable || selectable) {
                resolved.style.cursor = Cursor::Caret;
            }
        }

        // Computing text layout
        //--------------------------------------------------

        void measureText() {

            Probe::measureText(); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis

            struct Tracked {
                float current = 0;
                float max = 0;
                float min = 99999999.0f;
            };

            Tracked letter, word, line;

            // Track theoretical min/max letter, word, and line
            //--------------------------------------------------

            // Iterate through each character in the content, in its span's font.
            // A word runs on across a run seam: only a space or a line break ends it.
            size_t s = 0;
            for (size_t i = 0; i < strContent.size(); i++) {

                const char c = strContent[i];
                while (i >= spans[s].end && s + 1 < spans.size()) { s++; }
                Font& fontRef = *spans[s].font;

                // Track current
                const unsigned char code = static_cast<unsigned char>(c);
                letter.current = code >= 32 && code != 127 && code < Font::Slots
                    ? fontRef.glyphs[code].advance
                    : 0.0f;
                word.current += letter.current;
                line.current += letter.current;

                // Always track max char
                letter.min = std::min(letter.min, letter.current);
                letter.max = std::max(letter.max, letter.current);

                bool wordBreak = (c == ' ');
                bool lineBreak = (c == '\n' || c == '\r');

                // End of word (lines also count)
                if (wordBreak || lineBreak) {
                    word.min = std::min(word.min, word.current);
                    word.max = std::max(word.max, word.current);
                    word.current = 0;
                }

                // End of line
                if (lineBreak) {
                    line.min = std::min(line.min, line.current);
                    line.max = std::max(line.max, line.current);
                    line.current = 0;
                }
            }

            // Min/max any that weren't caught in the loop
            //--------------------------------------------------

            letter.min = std::min(letter.min, letter.current);
            letter.max = std::max(letter.max, letter.current);

            word.min = std::min(word.min, word.current);
            word.max = std::max(word.max, word.current);

            line.min = std::min(line.min, line.current);
            line.max = std::max(line.max, line.current);

            // We set our actual min/max depending on the wrap mode
            switch (resolved.style.text.wrap) {

                case (Wrap::BreakChar): {
                    minWidth = letter.max;
                    maxWidth = line.max;
                    break;
                }

                case (Wrap::BreakWord): {
                    minWidth = word.max;
                    maxWidth = line.max;
                    break;
                }

                default: {
                    minWidth = line.min;
                    maxWidth = line.max;
                    break;
                }
            }

            // The minimum height is one line of the tallest look
            minHeight = spans.front().font->lineHeight;
            for (Span& span : spans) {
                minHeight = std::max(minHeight, span.font->lineHeight);
            }
        }

        // Wrap the content at wrapWidth into lines, each char measured in its span's font;
        // sets advances, each line's height and baseline, and width/height.
        void layoutText(float wrapWidth) {

            Probe::layoutText(); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis

            // Layout text
            //--------------------------------------------------

            if (!font) { return; }

            const float maxWidth = wrapWidth;
            lines.clear();
            advances.assign(strContent.size(), 0.0f);

            size_t idx = 0;
            size_t s = 0;

            float x = 0;
            float y = font->ascent;

            Line line = { "", idx, idx, { x, y, 0.0f, 0.0f } };

            int last = strContent.size() - 1;

            std::string chunk = "";
            float chunkWidth = 0.0f;
            size_t chunkStart = 0;

            for (char c : strContent) {

                while (idx >= spans[s].end && s + 1 < spans.size()) { s++; }
                const unsigned char code = static_cast<unsigned char>(c);
                if (code >= 32 && code != 127 && code < Font::Slots) {
                    advances[idx] = spans[s].font->glyphs[code].advance;
                }

                bool isWordEnd;

                switch (resolved.style.text.wrap) {
                    case (Wrap::BreakChar): { isWordEnd = true; break; }
                    case (Wrap::BreakWord): { isWordEnd = (c == ' '); break; }
                    case (Wrap::BreakLine): { isWordEnd = (c == '.'); break; }
                    default: { isWordEnd = false; }
                }

                bool isNewLine = (c == '\n' || c == '\r');

                bool checkWrap = isWordEnd || idx == last;
                bool forceWrap = isNewLine;

                // If we are being forced to make a new line
                if (forceWrap) {

                    // If current chunk would fit, add it first
                    if (line.rect.w + chunkWidth <= maxWidth || chunkStart == 0) {

                        // Add chunk to line
                        line.rect.w += chunkWidth;
                        line.content += chunk;
                        line.end = idx - 1;

                        // Reset chunk
                        chunk = "";
                        chunkWidth = 0.0f;
                        chunkStart = idx;

                        lines.push_back(line);
                        line = { "", chunkStart, idx, { x, y, 0.0f, 0.0f } };
                    }

                    // If current chunk would not fit, add it last
                    else {

                        lines.push_back(line);
                        line = { "", chunkStart, idx, { x, y, 0.0f, 0.0f } };

                        // Add chunk to line
                        line.rect.w += chunkWidth;
                        line.content += chunk;
                        line.end = idx - 1;

                        // Reset chunk
                        chunk = "";
                        chunkWidth = 0.0f;
                        chunkStart = idx;
                    }

                    chunk += c;
                }

                // If we should check to see if this chunk fits
                else if (checkWrap) {

                    // Add char to chunk
                    chunk += c;
                    if (code >= 32 && code != 127 && code < Font::Slots) {
                        chunkWidth += advances[idx];
                    }

                    // If current chunk would not fit, start a new line
                    if (line.rect.w + chunkWidth > maxWidth && chunkStart != 0) {
                        lines.push_back(line);
                        line = { "", chunkStart, idx, { x, y, 0.0f, 0.0f } };
                    }

                    // Add chunk to new line
                    line.rect.w += chunkWidth;
                    line.content += chunk;
                    line.end = idx;

                    // Reset chunk
                    chunk = "";
                    chunkWidth = 0.0f;
                    chunkStart = idx + 1;
                }

                else {

                    // Add char to chunk
                    chunk += c;
                    if (code >= 32 && code != 127 && code < Font::Slots) {
                        chunkWidth += advances[idx];
                    }
                }

                idx += 1;
            }

            lines.push_back(line);

            // Line heights and baselines
            //--------------------------------------------------

            // A line is as tall as the tallest look among its glyphs (spaces and breaks
            // do not count), with its baseline below the largest ascent. A line with no
            // glyphs takes the look it starts in.
            s = 0;
            for (Line& line : lines) {

                while (line.start >= spans[s].end && s + 1 < spans.size()) { s++; }
                line.rect.h = spans[s].font->lineHeight;
                line.ascent = spans[s].font->ascent;
                bool seen = false;

                size_t at = line.start;
                for (char c : line.content) {

                    while (at >= spans[s].end && s + 1 < spans.size()) { s++; }
                    const unsigned char code = static_cast<unsigned char>(c);
                    at += 1;
                    if (code <= 32 || code == 127 || code >= Font::Slots) { continue; }

                    const Font& glyphFont = *spans[s].font;
                    if (!seen) {
                        line.rect.h = glyphFont.lineHeight;
                        line.ascent = glyphFont.ascent;
                        seen = true;
                        continue;
                    }

                    // Grow only when this look reaches higher or lower than the line so far
                    float below = line.rect.h - line.ascent;
                    float glyphBelow = glyphFont.lineHeight - glyphFont.ascent;
                    if (glyphFont.ascent > line.ascent || glyphBelow > below) {
                        line.ascent = std::max(line.ascent, glyphFont.ascent);
                        line.rect.h = line.ascent + std::max(below, glyphBelow);
                    }
                }
            }

            // Measure dims
            //--------------------------------------------------

            width = 0;
            height = 0;

            for (Line& line : lines) {
                height += line.rect.h;
                width = std::max(width, line.rect.w);
            }
        }

        // Here we compute the layout ourselves
        // w.min = widest unbreakable run, w.max = unwrapped width, h = height
        // wrapped at the granted inner width when set (second layout run),
        // else at max.innerWidth (the minimum height).
        void computeLayout() override {

            layout = Layout();

            float wrapWidth = resolved.innerWidth > 0.0f ? resolved.innerWidth : resolved.max.innerWidth;
            if (!layoutCached || layoutContent != strContent || layoutRuns != runs.get() || layoutFont != font ||
                layoutWidth != wrapWidth || layoutWrap != resolved.style.text.wrap) {
                this->layoutText(wrapWidth);
                layoutCached = true; layoutContent = strContent; layoutRuns = runs.get(); layoutFont = font;
                layoutWidth = wrapWidth; layoutWrap = resolved.style.text.wrap; ++layoutRevision;
            }

            layout.size.w = { .val = minWidth, .min = minWidth, .max = maxWidth };
            layout.size.h = { .val = height, .min = height };
        }

        void computePrimitives(Event& e) override {

            // Paint inputs: opacity cascades and colour transitions advance without a style revision.
            const Core::Color& color = resolved.style.text.color;
            bool paintChanged = paintOpacity != resolved.opacity || paintColor.r != color.r ||
                paintColor.g != color.g || paintColor.b != color.b || paintColor.a != color.a;
            paintOpacity = resolved.opacity; paintColor = color;
            text->data->opacity = resolved.opacity;
            line->data->opacity = resolved.opacity;
            text->data->color = { color.r, color.g, color.b, color.a };
            // A run without a colour of its own follows the Text's (and its transitions).
            for (Look& look : looks) {
                Core::Color lookColor = color;
                if (look.style->text.color) { lookColor = look.style->text.color; }
                look.text->data->opacity = resolved.opacity;
                look.text->data->color = { lookColor.r, lookColor.g, lookColor.b, lookColor.a };
            }
            float size = resolved.style.text.size.val;
            if (!size) size = 12.0f;
            bool styleChanged = glyphStyleObserver.changed(styleRev);
            bool changed = !glyphsCached || styleChanged || !rect.compare(glyphRect) ||
                glyphScale != shared->canvas->details.scale || glyphLayoutRevision != layoutRevision ||
                glyphFontSize != size || glyphPadLeft != resolved.pad.l.val || glyphPadTop != resolved.pad.t.val ||
                glyphEditable != bool(editable) || (editable && (glyphCursor != cursor ||
                    glyphSelectStart != selectAnchor || glyphSelectEnd != selectEnd));
            // Nothing the primitives depend on moved (Box gates on the same styleRev and rect): skip everything.
            Probe::textPrimitives(changed || paintChanged); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis
            if (!changed && !paintChanged) { return; }
            if (!changed) { Box::computePrimitives(e); return; }
            Probe::glyphRebuild(); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis
            glyphsCached = true; glyphRect = rect; glyphScale = shared->canvas->details.scale;
            glyphFontSize = size; glyphPadLeft = resolved.pad.l.val; glyphPadTop = resolved.pad.t.val;
            glyphLayoutRevision = layoutRevision; glyphEditable = editable;
            glyphCursor = cursor; glyphSelectStart = selectAnchor; glyphSelectEnd = selectEnd;

            // Set font size
            text->fontSize = size;

            text->xPos = rect.x + resolved.pad.l.val;
            text->yPos = rect.y + resolved.pad.t.val;

            float runningY = 0;

            for (Line& line : lines) {

                line.rect.x = std::round(rect.x + resolved.pad.l.val);
                line.rect.y = std::round(runningY + rect.y + resolved.pad.t.val);

                runningY += line.rect.h;
            }

            // Hand each line to the primitives, cut at the seams where the look changes.
            // A piece sits on its line's baseline; the next piece starts where the last
            // glyph's advance ends, as the primitive itself would place it. One look: one piece per line.
            text->lines.clear();
            for (Look& look : looks) {
                look.text->lines.clear();
                look.text->xPos = text->xPos;
                look.text->yPos = text->yPos;
            }

            size_t s = 0;
            for (Line& line : lines) {

                while (line.start >= spans[s].end && s + 1 < spans.size()) { s++; }
                Primitives::Text* drawer = spans[s].text;
                const Font* pieceFont = spans[s].font;
                Primitives::Text::Line piece = { "", line.start, line.start,
                    { line.rect.x, line.rect.y + (line.ascent - pieceFont->ascent), 0.0f, line.rect.h } };

                float pen = line.rect.x;
                unsigned char prev = 0;
                size_t idx = line.start;

                for (char c : line.content) {

                    while (idx >= spans[s].end && s + 1 < spans.size()) { s++; }

                    // A seam: close this piece and open the next where this one's pen stopped
                    if (spans[s].text != drawer) {
                        piece.end = idx - 1;
                        drawer->lines.push_back(piece);
                        float next = pen + pieceFont->glyphs[prev].advance;
                        drawer = spans[s].text;
                        pieceFont = spans[s].font;
                        prev = 0;
                        pen = next;
                        piece = { "", idx, idx,
                            { next, line.rect.y + (line.ascent - pieceFont->ascent), 0.0f, line.rect.h } };
                    }

                    piece.content += c;
                    piece.rect.w += advances[idx];

                    const unsigned char code = static_cast<unsigned char>(c);
                    if (code >= 32 && code != 127 && code < Font::Slots) {
                        pen += pieceFont->glyphs[prev].advance + pieceFont->glyphs[code].kerning[prev];
                        prev = code;
                    }
                    idx += 1;
                }

                piece.end = line.end;
                drawer->lines.push_back(piece);
            }

            text->compute();
            for (Look& look : looks) {
                look.text->compute();
            }

            // Skip cursor/region calculations if not editable
            if (!editable) { return Box::computePrimitives(e); }

            // Place cursor at cursor pos
            //--------------------------------------------------

            line->lines.clear();

            for (Line& line : lines) {

                if (line.end + 1 < cursor) { continue; }
                if (line.start > cursor) { continue; }

                int idx = line.start;
                float cursor_x = line.rect.x;

                // Get x position at line56
                for (size_t k = 0; k < line.content.size(); k++) {

                    if (idx == cursor) {
                        break;
                    }

                    cursor_x += advances[idx];
                    idx += 1;
                }
                
                // Place line at cursor position
                this->line->lines.push_back({
                    .points = { { cursor_x, line.rect.y }, { cursor_x, line.rect.y + line.rect.h } }, 
                    .color = { 0, 0, 0, 1 }, .strokeWidth = 1.0f, .smoothing = 0.0f
                });

                break;
            }

            // Highlight selected region(s)
            //--------------------------------------------------

            if (selectEnd != selectAnchor) {

                int leftMost = std::min(selectAnchor, selectEnd);
                int rightMost = std::max(selectAnchor, selectEnd);

                // Add select lines
                for (Line& line : lines) {

                    // Skip if this line would not contain what we're looking for
                    if (line.end + 1 < leftMost) { continue; }
                    if (line.start + 1 > rightMost) { continue; }

                    int idx = line.start;
                    float left_x = line.rect.x;
                    float right_x = line.rect.x;

                    for (size_t k = 0; k < line.content.size(); k++) {

                        const float advance = advances[idx];
                        if (idx < leftMost) { left_x += advance; }
                        if (idx < rightMost) { right_x += advance; }

                        idx += 1;
                    }

                    if (right_x - left_x < 0.1) { right_x = left_x + 5.0f; }

                    float line_y = line.rect.y + 0.5f * line.rect.h;
                    float line_width = line.rect.h;

                    // Place line at cursor position
                    this->line->lines.push_back({
                        .points = { { left_x, line_y }, { right_x, line_y } }, 
                        .color = { 0, 0, 1, 0.2 }, .strokeWidth = line_width, .smoothing = 0.0f
                    });
                }
            }

            line->data->opacity = resolved.opacity;
            line->compute();

            Box::computePrimitives(e);
        }

        void draw(Event& e) override {

            Box::draw(e);

            // Always draw text: the Text's own look, then each run style's
            text->draw();
            for (Look& look : looks) {
                look.text->draw();
            }

            // Draw line only if editable
            if (targetFlags.focus && editable) { line->draw(); }
        }
    };
};
