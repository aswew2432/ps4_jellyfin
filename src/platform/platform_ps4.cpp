// PS4 platform (OpenOrbis homebrew): Piglet GPU context, DualShock 4 input,
// precompiled shaders, logging and files. Adapted from Stremio PS4 (GPL-3.0),
// verified there on FW 11.02.

#include "platform.h"
#include "threads.h"

#include "../render/gl.h"

#include <orbis/Pad.h>
#include <orbis/Sysmodule.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>

#include <cstdarg>
#include <cerrno>
#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

bool g_gnm_loaded = false;

// SceSystemServiceStatus (Sony SDK layout; the OpenOrbis header has no
// signature). Padded generously.
struct SystemServiceStatus {
	int32_t event_count;
	bool system_ui_overlaid;
	bool in_background;
	bool cpu_mode7_normal;
	bool live_streaming;
	bool out_of_vr_area;
	uint8_t reserved[251];
};
extern "C" int32_t system_service_get_status(SystemServiceStatus *status) __asm__("sceSystemServiceGetStatus");
bool g_system_service = false;

namespace {

const char *LOG_DIR = "/data/jellyfin";
const char *LOG_PATH = "/data/jellyfin/log.txt";
const size_t MAX_DATA_FILE = 2 * 1024 * 1024;
const double FRAME_SECONDS = 1.0 / 60.0;

FILE *g_log = nullptr;
int g_log_client = -1; // protected by log_mutex(); best-effort live log stream
bool g_log_server_started = false; // main-thread only
EGLDisplay g_display = EGL_NO_DISPLAY;
EGLSurface g_surface = EGL_NO_SURFACE;
EGLContext g_context = EGL_NO_CONTEXT;
int g_width = 1920, g_height = 1080;
int g_pad = -1;
double g_last_present = 0.0;

threads::Mutex &log_mutex() {
	static threads::Mutex mutex;
	return mutex;
}

// Table exported by libScePrecompiledShaders (layout from the OpenOrbis
// Piglet sample).
struct PrecompiledShader {
	char *ident;
	unsigned char hash[16];
	uint64_t len;
	unsigned char *code;
};
extern "C" PrecompiledShader scePrecompiledShaderEntries[];
std::map<std::string, PrecompiledShader *> g_shaders;

GLuint load_binary(GLenum type, const char *name) {
	auto it = g_shaders.find(name);
	if (it == g_shaders.end()) {
		platform::log("precompiled shader %s not found", name);
		return 0;
	}
	if (!it->second || !it->second->code || it->second->len == 0 || it->second->len > 0x7fffffff) {
		platform::log("precompiled shader %s has an invalid descriptor", name);
		return 0;
	}
	GLuint sh = glCreateShader(type);
	if (!sh) {
		platform::log("glCreateShader(%s) returned 0", name);
		return 0;
	}
	glShaderBinary(1, &sh, 0, it->second->code, (GLsizei)it->second->len);
	if (glGetError() != GL_NO_ERROR) {
		platform::log("glShaderBinary(%s) failed", name);
		glDeleteShader(sh);
		return 0;
	}
	return sh;
}

bool init_gpu() {
	const char *sandbox = sceKernelGetFsSandboxRandomWord();
	if (!sandbox || !sandbox[0]) {
		platform::log("GPU: sceKernelGetFsSandboxRandomWord returned no sandbox id");
		return false;
	}
	const std::string prefix = std::string("/") + sandbox + "/common/lib/";
	int piglet_start_rc = 0, shaders_start_rc = 0;
	const int piglet = (int)sceKernelLoadStartModule((prefix + "libScePigletv2VSH.sprx").c_str(), 0, nullptr, 0, nullptr, &piglet_start_rc);
	const int shaders = (int)sceKernelLoadStartModule((prefix + "libScePrecompiledShaders.sprx").c_str(), 0, nullptr, 0, nullptr, &shaders_start_rc);
	platform::log("Piglet module 0x%08X (start 0x%08X), shaders 0x%08X (start 0x%08X)",
			(uint32_t)piglet, (uint32_t)piglet_start_rc, (uint32_t)shaders, (uint32_t)shaders_start_rc);
	if (piglet < 0 || shaders < 0 || piglet_start_rc < 0 || shaders_start_rc < 0) return false;
	for (PrecompiledShader *e = scePrecompiledShaderEntries; e && e->ident; ++e) {
		if (!e->code || e->len == 0 || e->len > 0x7fffffff) continue;
		g_shaders[e->ident] = e;
	}
	if (g_shaders.empty()) {
		platform::log("GPU: no usable precompiled shaders");
		return false;
	}

	OrbisPglConfig cfg;
	memset(&cfg, 0, sizeof(cfg));
	cfg.size = sizeof(cfg);
	cfg.flags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
	cfg.processOrder = 1;
	// Piglet reserves this as direct memory up front. The OpenOrbis sample's
	// 250 + 512 MB left none for the video decoder (AvPlayer's allocations
	// failed with 0x80020023); the UI needs far less (image cache <= ~150 MB).
	cfg.systemSharedMemorySize = 128 * 1024 * 1024;
	cfg.videoSharedMemorySize = 256 * 1024 * 1024;
	cfg.maxMappedFlexibleMemory = 170 * 1024 * 1024;
	cfg.drawCommandBufferSize = 1 * 1024 * 1024;
	cfg.lcueResourceBufferSize = 1 * 1024 * 1024;
	cfg.dbgPosCmd_0x40 = g_width;
	cfg.dbgPosCmd_0x44 = g_height;
	cfg.unk_0x5C = 2;
	if (!scePigletSetConfigurationVSH(&cfg)) {
		platform::log("scePigletSetConfigurationVSH failed");
		return false;
	}
	g_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	EGLint major = 0, minor = 0;
	if (g_display == EGL_NO_DISPLAY || !eglInitialize(g_display, &major, &minor)) {
		platform::log("EGL init failed 0x%X", eglGetError());
		return false;
	}
	if (!eglBindAPI(EGL_OPENGL_ES_API)) {
		platform::log("eglBindAPI failed 0x%X", eglGetError());
		return false;
	}
	if (!eglSwapInterval(g_display, 0)) {
		platform::log("eglSwapInterval(0) failed 0x%X; rendering may be throttled", eglGetError());
	} // with vsync on, eglSwapBuffers can block on Piglet
	const EGLint attribs[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_NONE };
	EGLConfig config;
	EGLint n = 0;
	if (!eglChooseConfig(g_display, attribs, &config, 1, &n) || n < 1) {
		platform::log("no EGL config");
		return false;
	}
	static OrbisPglWindow window = { 0, (khronos_uint32_t)g_width, (khronos_uint32_t)g_height };
	const EGLint window_attribs[] = { EGL_RENDER_BUFFER, EGL_BACK_BUFFER, EGL_NONE };
	g_surface = eglCreateWindowSurface(g_display, config, &window, window_attribs);
	const EGLint context_attribs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	g_context = eglCreateContext(g_display, config, EGL_NO_CONTEXT, context_attribs);
	if (g_surface == EGL_NO_SURFACE || g_context == EGL_NO_CONTEXT || !eglMakeCurrent(g_display, g_surface, g_surface, g_context)) {
		platform::log("EGL surface/context failed 0x%X", eglGetError());
		return false;
	}
	const GLubyte *version = glGetString(GL_VERSION);
	if (version) platform::log("GL_VERSION=%s", (const char *)version);
	else platform::log("glGetString(GL_VERSION) returned null (GL error 0x%X)", glGetError());
	return true;
}

// Controller: with the Piglet privileges this app needs, sceUserServiceInitialize
// crashes unless the UserService and Pad modules are loaded first.
bool init_pad() {
	const int32_t user_module = (int32_t)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
	const int32_t pad_module = (int32_t)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_PAD);
	if (user_module < 0 || pad_module < 0) {
		platform::log("pad: module load failed (UserService 0x%08X, Pad 0x%08X)", (uint32_t)user_module, (uint32_t)pad_module);
		return false;
	}
	OrbisUserServiceInitializeParams param;
	memset(&param, 0, sizeof(param));
	param.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
	const int user_init = sceUserServiceInitialize(&param);
	if (user_init < 0) {
		platform::log("pad: sceUserServiceInitialize failed 0x%08X", (uint32_t)user_init);
		return false;
	}
	int user = ORBIS_USER_SERVICE_USER_ID_SYSTEM;
	const int user_rc = sceUserServiceGetInitialUser(&user);
	if (user_rc < 0 || user < 0) {
		platform::log("pad: sceUserServiceGetInitialUser failed 0x%08X (user %d)", (uint32_t)user_rc, user);
		return false;
	}
	const int pad_init = scePadInit();
	if (pad_init < 0) {
		platform::log("pad: scePadInit failed 0x%08X", (uint32_t)pad_init);
		return false;
	}
	g_pad = scePadOpen(user, 0, 0, nullptr);
	if (g_pad < 0) platform::log("pad: scePadOpen failed 0x%08X", (uint32_t)g_pad);
	return g_pad >= 0;
}

void *log_server_worker(void *) {
	const int listener = socket(AF_INET, SOCK_STREAM, 0);
	if (listener < 0) {
		platform::log("log server: socket failed errno %d", errno);
		return nullptr;
	}
	int yes = 1;
	if (setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) < 0) {
		platform::log("log server: SO_REUSEADDR failed errno %d", errno);
	}
	sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(3232);
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(listener, (sockaddr *)&addr, sizeof(addr)) < 0) {
		platform::log("log server: bind tcp/3232 failed errno %d", errno);
		close(listener);
		return nullptr;
	}
	if (listen(listener, 1) < 0) {
		platform::log("log server: listen failed errno %d", errno);
		close(listener);
		return nullptr;
	}
	platform::log("log server: listening on tcp/3232 (trusted LAN only)");

	for (;;) {
		sockaddr_in peer;
		socklen_t peer_len = sizeof(peer);
		const int client = accept(listener, (sockaddr *)&peer, &peer_len);
		if (client < 0) {
			if (errno == EINTR) continue;
			platform::log("log server: accept failed errno %d", errno);
			sceKernelUsleep(250000);
			continue;
		}
		if (fcntl(client, F_SETFL, O_NONBLOCK) < 0) {
			platform::log("log server: couldn't set client nonblocking errno %d", errno);
			close(client);
			continue;
		}
#ifdef SO_NOSIGPIPE
		if (setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)) < 0) {
			platform::log("log server: SO_NOSIGPIPE failed errno %d", errno);
			close(client);
			continue;
		}
#endif
		{
			threads::Lock lock(log_mutex());
			g_log_client = client;
		}
		platform::log("log client connected from %s", inet_ntoa(peer.sin_addr));
		bool connected = true;
		while (connected) {
			char discard[64];
			const ssize_t n = recv(client, discard, sizeof(discard), 0);
			if (n == 0) connected = false;
			else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) connected = false;
			sceKernelUsleep(100000);
		}
		{
			threads::Lock lock(log_mutex());
			if (g_log_client == client) g_log_client = -1;
		}
		close(client);
		platform::log("log client disconnected");
	}
	return nullptr;
}

} // namespace

namespace platform {

void start_log_server() {
	if (g_log_server_started) return;
	g_log_server_started = true;
	if (!threads::start(log_server_worker, nullptr, 512 * 1024, "jf_log_server")) {
		g_log_server_started = false;
		log("log server: failed to start listener thread");
	}
}

bool init(int width, int height) {
	errno = 0;
	const int mkdir_rc = sceKernelMkdir(LOG_DIR, 0777);
	if (mkdir_rc < 0 && errno != EEXIST) {
		printf("[jellyfin_ps4] create %s failed: rc 0x%08X errno %d\n", LOG_DIR, (uint32_t)mkdir_rc, errno);
	}
	g_log = fopen(LOG_PATH, "w");
	g_width = width;
	g_height = height;
	if (!g_log) printf("[jellyfin_ps4] couldn't open %s; console output only\n", LOG_PATH);
	log("Jellyfin PS4 %s starting", APP_VERSION);
	// FreeType is a system module that must be loaded before FT_Init_FreeType.
	const int freetype = sceSysmoduleLoadModule(ORBIS_SYSMODULE_FREETYPE_OL);
	if (freetype < 0) log("FreeType module load failed: 0x%08X", (uint32_t)freetype);
	else log("FreeType module: 0x%08X", (uint32_t)freetype);
	const int ss = (int)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
	g_system_service = ss == 0;
	if (!g_system_service) log("SystemService module load failed: 0x%08X", (uint32_t)ss);
	else log("SystemService module: 0x%08X", (uint32_t)ss);
	// Controller first (the order of the OpenOrbis input sample), then GPU.
	if (!init_pad()) log("controller unavailable; UI will run without pad input");
	if (!init_gpu()) {
		return false;
	}
	g_last_present = now();
	return true;
}

bool poll(uint32_t &held) {
	// All DualShock 4 input is translated here. Unknown/raw bits deliberately
	// hit the default case and are ignored; they can never index a table or
	// dispatch through an unchecked callback.
	held = 0;
	if (g_pad < 0) return true;

	OrbisPadData data;
	memset(&data, 0, sizeof(data));
	const int read_rc = scePadReadState(g_pad, &data);
	if (read_rc != 0) {
		static bool logged_read_error = false;
		if (!logged_read_error) {
			log("pad: scePadReadState failed 0x%08X", (uint32_t)read_rc);
			logged_read_error = true;
		}
		return true;
	}
	if (!data.connected) return true;

	// OpenOrbis' pad header omits the Share constant; the standard DS4
	// button bit is 0x0001. It is mapped and safely ignored unless explicitly
	// consumed by the app-level debug-overlay toggle.
	for (unsigned bit = 0; bit < 32; ++bit) {
		const uint32_t raw = 1u << bit;
		if ((data.buttons & raw) == 0) continue;
		switch (raw) {
			case 0x0001u: held |= BUTTON_SHARE; break;
			case ORBIS_PAD_BUTTON_L3: held |= BUTTON_L3; break;
			case ORBIS_PAD_BUTTON_R3: held |= BUTTON_R3; break;
			case ORBIS_PAD_BUTTON_OPTIONS: held |= BUTTON_OPTIONS; break;
			case ORBIS_PAD_BUTTON_UP: held |= BUTTON_UP; break;
			case ORBIS_PAD_BUTTON_RIGHT: held |= BUTTON_RIGHT; break;
			case ORBIS_PAD_BUTTON_DOWN: held |= BUTTON_DOWN; break;
			case ORBIS_PAD_BUTTON_LEFT: held |= BUTTON_LEFT; break;
			case ORBIS_PAD_BUTTON_L2: held |= BUTTON_L2; break;
			case ORBIS_PAD_BUTTON_R2: held |= BUTTON_R2; break;
			case ORBIS_PAD_BUTTON_L1: held |= BUTTON_L1; break;
			case ORBIS_PAD_BUTTON_R1: held |= BUTTON_R1; break;
			case ORBIS_PAD_BUTTON_TRIANGLE: held |= BUTTON_TRIANGLE; break;
			case ORBIS_PAD_BUTTON_CIRCLE: held |= BUTTON_BACK; break;
			case ORBIS_PAD_BUTTON_CROSS: held |= BUTTON_ACCEPT; break;
			case ORBIS_PAD_BUTTON_SQUARE: held |= BUTTON_SQUARE; break;
			case ORBIS_PAD_BUTTON_TOUCH_PAD: held |= BUTTON_TOUCHPAD; break;
			default: break;
		}
	}

	// Left stick works like the D-pad.
	const int sx = (int)data.leftStick.x - 128, sy = (int)data.leftStick.y - 128;
	if (sx < -64) held |= BUTTON_LEFT;
	if (sx > 64) held |= BUTTON_RIGHT;
	if (sy < -64) held |= BUTTON_UP;
	if (sy > 64) held |= BUTTON_DOWN;
	return true;
}

bool load_gnm_driver() {
	if (g_gnm_loaded) return true;
	// System libraries live under the sandbox's random folder name.
	const std::string path = std::string("/") + sceKernelGetFsSandboxRandomWord() + "/common/lib/libSceGnmDriver.sprx";
	int rc = (int)sceKernelLoadStartModule(path.c_str(), 0, nullptr, 0, nullptr, nullptr);
	log("load %s -> 0x%08X", path.c_str(), rc);
	if (rc < 0) {
		rc = (int)sceKernelLoadStartModule("/system/common/lib/libSceGnmDriver.sprx", 0, nullptr, 0, nullptr, nullptr);
		log("load /system/common/lib/libSceGnmDriver.sprx -> 0x%08X", rc);
	}
	g_gnm_loaded = rc >= 0;
	return g_gnm_loaded;
}

// Once GnmDriver is loaded the system won't suspend (or close) the app until
// it calls sceGnmSubmitDone, but each call makes the kernel wait for the GPU
// to go idle, which froze playback when done every frame. Closing always
// starts with the app behind the system UI or in the background, so only
// signal then.
void gnm_suspend_check() {
	static int frame = 0;
	static bool away = false;
	if (!g_gnm_loaded || !g_system_service) return;
	if (++frame % 6 == 0) { // ~10 times a second
		SystemServiceStatus st;
		memset(&st, 0, sizeof(st));
		if (system_service_get_status(&st) == 0) {
			const bool now_away = st.system_ui_overlaid || st.in_background;
			if (now_away != away) log("system UI %s (overlaid %d, background %d)", now_away ? "over the app" : "gone",
					st.system_ui_overlaid, st.in_background);
			away = now_away;
		}
	}
	(void)away; // GnmDriver is never loaded (no AvPlayer in this app)
}

void present() {
	if (!eglSwapBuffers(g_display, g_surface)) {
		static bool logged_swap_error = false;
		if (!logged_swap_error) {
			log("eglSwapBuffers failed 0x%X", eglGetError());
			logged_swap_error = true;
		}
	}
	gnm_suspend_check();
	// Vsync is off (see init_gpu), so cap at 60 fps ourselves.
	const double elapsed = now() - g_last_present;
	if (elapsed < FRAME_SECONDS) {
		sceKernelUsleep((uint32_t)((FRAME_SECONDS - elapsed) * 1e6));
	}
	g_last_present = now();
}

double now() {
	return sceKernelGetProcessTime() / 1e6;
}

std::string asset_path(const std::string &relative) {
	return "/app0/assets/" + relative;
}

void viewport(int &x, int &y, int &w, int &h) {
	x = 0;
	y = 0;
	w = g_width;
	h = g_height;
}

// Formats into a static buffer under a lock: callers include threads with
// small stacks (system library callbacks).
void log(const char *fmt, ...) {
	static char buf[1024];
	threads::Lock lock(log_mutex());
	va_list ap;
	va_start(ap, fmt);
	const int format_rc = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (format_rc < 0) snprintf(buf, sizeof(buf), "log formatting failed");
	printf("[jellyfin_ps4] %s\n", buf);
	if (g_log) {
		if (fprintf(g_log, "%s\n", buf) < 0 || fflush(g_log) != 0) {
			fclose(g_log);
			g_log = nullptr;
			printf("[jellyfin_ps4] log file write failed; continuing on stdout\n");
		}
	}
	if (g_log_client >= 0) {
		char line[1025];
		size_t len = strlen(buf);
		if (len > sizeof(line) - 2) len = sizeof(line) - 2;
		memcpy(line, buf, len);
		line[len++] = '\n';
		const ssize_t sent = send(g_log_client, line, len, 0);
		if (sent == 0 || (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
			const int stale = g_log_client;
			g_log_client = -1;
			close(stale);
		}
	}
}

unsigned int load_program(const char *vertex_name, const char *fragment_name) {
	GLuint vs = load_binary(GL_VERTEX_SHADER, vertex_name);
	GLuint fs = load_binary(GL_FRAGMENT_SHADER, fragment_name);
	if (!vs || !fs) {
		return 0;
	}
	GLuint prog = glCreateProgram();
	if (!prog) {
		platform::log("glCreateProgram returned 0");
		glDeleteShader(vs);
		glDeleteShader(fs);
		return 0;
	}
	glAttachShader(prog, vs);
	glAttachShader(prog, fs);
	glLinkProgram(prog);
	glDeleteShader(vs);
	glDeleteShader(fs);
	GLint ok = 0;
	glGetProgramiv(prog, GL_LINK_STATUS, &ok);
	if (!ok) {
		log("link %s + %s failed", vertex_name, fragment_name);
		glDeleteProgram(prog);
		return 0;
	}
	return prog;
}

bool should_quit() {
	return false;
}

std::string data_dir() {
	errno = 0;
	const int rc = sceKernelMkdir(LOG_DIR, 0777);
	if (rc < 0 && errno != EEXIST) log("data directory create failed: rc 0x%08X errno %d", (uint32_t)rc, errno);
	return "/data/jellyfin/";
}

int64_t unix_time() {
	OrbisKernelTimeval tv;
	if (sceKernelGettimeofday(&tv) != 0) {
		return 0;
	}
	return (int64_t)tv.tv_sec;
}

bool read_file(const std::string &path, std::string &out) {
	FILE *f = fopen(path.c_str(), "rb");
	if (!f) return false;
	out.clear();
	char buf[16384];
	bool ok = true;
	for (;;) {
		const size_t n = fread(buf, 1, sizeof(buf), f);
		if (n > 0) {
			if (n > MAX_DATA_FILE - out.size()) {
				log("data file exceeds %zu-byte limit: %s", MAX_DATA_FILE, path.c_str());
				ok = false;
				break;
			}
			out.append(buf, n);
		}
		if (n < sizeof(buf)) {
			if (ferror(f)) ok = false;
			break;
		}
	}
	if (fclose(f) != 0) ok = false;
	if (!ok) out.clear();
	return ok;
}

bool write_file(const std::string &path, const std::string &data) {
	if (data.size() > MAX_DATA_FILE) {
		log("refusing oversized data file (%zu bytes): %s", data.size(), path.c_str());
		return false;
	}
	FILE *f = fopen(path.c_str(), "wb");
	if (!f) return false;
	bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
	if (fflush(f) != 0) ok = false;
	if (fclose(f) != 0) ok = false;
	return ok;
}

bool remove_file(const std::string &path) {
	return ::remove(path.c_str()) == 0;
}

} // namespace platform
