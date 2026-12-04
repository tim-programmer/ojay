// SDL3 + OpenGL 3.3 Core Profile example: dynamic procedure loading via
// `gl_load(SDL_GL_GetProcAddress)`, GLSL shaders, VAO/VBO, and a rotating
// triangle transformed with `Math`'s `Quaternion` and `Matrix4`.
//
// Controls: Escape or Q quits. Optional `--frames N` exits after N frames.

#import "Basic";
#import "Math";
#import "String";
#import "SDL3";
#import "GL";

VERT_SRC :: #string END
#version 330 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec3 a_color;
uniform mat4 u_mvp;
out vec3 v_color;
void main() {
    v_color = a_color;
    gl_Position = u_mvp * vec4(a_pos, 0.0, 1.0);
}
END

FRAG_SRC :: #string END
#version 330 core
in vec3 v_color;
out vec4 frag_color;
void main() {
    frag_color = vec4(v_color, 1.0);
}
END

compile_shader :: (kind: GLenum, src: string) -> GLuint {
    shader := glCreateShader(kind);
    ptr := src.data;
    len := cast(GLint) src.count;
    glShaderSource(shader, 1, *ptr, *len);
    glCompileShader(shader);

    ok: GLint = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, *ok);
    if !ok {
        buf: [512] u8;
        glGetShaderInfoLog(shader, cast(GLsizei) buf.count, null, buf.data);
        print("shader compile error: %\n", to_string(buf.data));
        exit(1);
    }
    return shader;
}

link_program :: (vs: GLuint, fs: GLuint) -> GLuint {
    prog := glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);

    ok: GLint = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, *ok);
    if !ok {
        buf: [512] u8;
        glGetProgramInfoLog(prog, cast(GLsizei) buf.count, null, buf.data);
        print("program link error: %\n", to_string(buf.data));
        exit(1);
    }
    return prog;
}

parse_max_frames :: () -> s64 {
    args := get_command_line_arguments();
    i := 1;
    while i + 1 < args.count {
        if args[i] == "--frames" {
            n, ok := string_to_int(args[i + 1]);
            if ok && n > 0  return n;
        }
        i += 1;
    }
    return 0;
}

main :: () {
    max_frames := parse_max_frames();

    if !SDL_Init(SDL_INIT_VIDEO) {
        print("SDL_Init failed: %\n", SDL_GetErrorString());
        exit(1);
    }
    defer SDL_Quit();

    SDL_GL_SetAttribute(.SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(.SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(.SDL_GL_CONTEXT_PROFILE_MASK, cast(s32) SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(.SDL_GL_DOUBLEBUFFER, 1);

    win := SDL_CreateWindow("ojay SDL3 + OpenGL 3.3", 800, 600, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    if !win {
        print("SDL_CreateWindow failed: %\n", SDL_GetErrorString());
        exit(1);
    }
    defer SDL_DestroyWindow(win);

    gl_ctx := SDL_GL_CreateContext(win);
    if !gl_ctx {
        print("SDL_GL_CreateContext failed: %\n", SDL_GetErrorString());
        exit(1);
    }
    defer SDL_GL_DestroyContext(gl_ctx);
    SDL_GL_SetSwapInterval(1);

    loaded := gl_load(SDL_GL_GetProcAddress);
    print("OpenGL % (% procs loaded)\n", to_string(glGetString(GL_VERSION)), loaded);

    vs := compile_shader(GL_VERTEX_SHADER, VERT_SRC);
    fs := compile_shader(GL_FRAGMENT_SHADER, FRAG_SRC);
    prog := link_program(vs, fs);
    glDeleteShader(vs);
    glDeleteShader(fs);
    defer glDeleteProgram(prog);

    // Interleaved vertices: x, y, r, g, b
    verts := float32.[
         0.0,   0.65,   1.0, 0.25, 0.25,
        -0.60, -0.45,   0.25, 1.0, 0.35,
         0.60, -0.45,   0.25, 0.45, 1.0,
    ];

    vao, vbo: GLuint;
    glGenVertexArrays(1, *vao);
    glGenBuffers(1, *vbo);
    defer glDeleteVertexArrays(1, *vao);
    defer glDeleteBuffers(1, *vbo);

    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, cast(GLsizeiptr) (verts.count * size_of(float32)), verts.data, GL_STATIC_DRAW);

    stride := cast(GLsizei) (5 * size_of(float32));
    glVertexAttribPointer(0, 2, GL_FLOAT, cast(GLboolean) GL_FALSE, stride, null);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, cast(GLboolean) GL_FALSE, stride, cast(*void) (2 * size_of(float32)));
    glEnableVertexAttribArray(1);

    u_mvp := glGetUniformLocation(prog, "u_mvp");

    running := true;
    angle: float32 = 0.0;
    frames: s64 = 0;

    while running {
        ev: SDL_Event;
        while SDL_PollEvent(*ev) {
            if ev.type == cast(u32) SDL_EVENT_QUIT {
                running = false;
            } else if ev.type == cast(u32) SDL_EVENT_KEY_DOWN {
                if ev.key.key == SDLK_ESCAPE || ev.key.key == SDLK_Q  running = false;
            }
        }

        w, h: s32 = 800, 600;
        SDL_GetWindowSizeInPixels(win, *w, *h);
        glViewport(0, 0, w, h);

        glClearColor(0.08, 0.10, 0.15, 1.0);
        glClear(GL_COLOR_BUFFER_BIT);

        aspect := ifx h > 0 then cast(float32) w / cast(float32) h else 1.0;
        proj := make_orthographic_projection_matrix(-aspect, aspect, -1.0, 1.0, -1.0, 1.0);
        rot := rotation_matrix(make_quaternion_from_axis_and_angle(make_vector3(0, 0, 1), angle));
        mvp := proj * rot;

        glUseProgram(prog);
        glUniformMatrix4fv(u_mvp, 1, cast(GLboolean) GL_TRUE, mvp.floats.data);
        glBindVertexArray(vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        SDL_GL_SwapWindow(win);
        angle += 0.025;
        frames += 1;
        if max_frames > 0 && frames >= max_frames  break;
    }

    print("rendered % GL frames\n", frames);
}
