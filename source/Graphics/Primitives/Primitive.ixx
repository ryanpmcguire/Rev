module;

export module Rev.Primitive;

import Rev.Graphics.Canvas;

export namespace Rev::Primitives {

    using namespace Rev::Graphics;

    struct Primitive {

        Canvas* canvas;

        // Create
        Primitive(Canvas* canvas) {
            this->canvas = canvas;
            if (this->canvas) { this->canvas->invalidate(); }
        }

        // Destroy
        ~Primitive() {
            if (this->canvas) { this->canvas->invalidate(); }
        }

        virtual void compute() {

        }

        // Draw
        virtual void draw() {
            
        }
    };
};