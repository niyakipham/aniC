#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <signal.h>
#include <time.h>
#include <errno.h>

/* --- CÁC THƯ VIỆN BỔ SUNG ĐỂ FIX LỖI --- */
#include <ctype.h>  // Fix lỗi: isalnum
#include <pwd.h>    // Fix lỗi: getpwuid, struct passwd
#include <dirent.h> // Fix lỗi: DIR, opendir, closedir

/* --- CONFIGURATION & CONSTANTS --- */
#define MAX_PATH 1024
#define MAX_CMD 4096
#define MAX_BUFFER 8192

const char *SCRIPT_URL = "https://raw.githubusercontent.com/NiyakiPham/anisub/main/anisub.sh";

// Global Paths
char CONFIG_DIR[MAX_PATH];
char CONFIG_FILE[MAX_PATH];
char HISTORY_FILE[MAX_PATH];
char FAVORITES_FILE[MAX_PATH];
char LOCAL_DATA_FILE[MAX_PATH];
char DEFAULT_PLAYER[64] = "mpv";
char DEFAULT_DOWNLOAD_DIR[MAX_PATH];
char PLAYER[64];
char DOWNLOAD_DIR[MAX_PATH];
pid_t PLAYER_PID = -1;

/* --- UTILITY FUNCTIONS --- */

void get_home_dir(char *buffer) {
    const char *home = getenv("HOME");
    if (home == NULL) {
        struct passwd *pw = getpwuid(getuid());
        if (pw) {
            strcpy(buffer, pw->pw_dir);
        } else {
            // Fallback nếu không tìm thấy user (ít xảy ra)
            strcpy(buffer, "/tmp");
        }
    } else {
        strcpy(buffer, home);
    }
}

void trim_newline(char *str) {
    char *pos;
    if ((pos = strchr(str, '\n')) != NULL)
        *pos = '\0';
}

void setup_paths() {
    char home[MAX_PATH];
    get_home_dir(home);

    snprintf(CONFIG_DIR, MAX_PATH, "%s/.config/anisub_cli", home);
    snprintf(CONFIG_FILE, MAX_PATH, "%s/config.cfg", CONFIG_DIR);
    snprintf(HISTORY_FILE, MAX_PATH, "%s/history.log", CONFIG_DIR);
    snprintf(FAVORITES_FILE, MAX_PATH, "%s/favorites.txt", CONFIG_DIR);
    
    char cwd[MAX_PATH];
    if (getcwd(cwd, sizeof(cwd)) != NULL) {
        snprintf(LOCAL_DATA_FILE, MAX_PATH, "%s/assets/aniw_export_2026-01-14.csv", cwd);
    } else {
        strcpy(LOCAL_DATA_FILE, "/tmp/aniw.csv");
    }

    snprintf(DEFAULT_DOWNLOAD_DIR, MAX_PATH, "%s/Downloads/anime", home);
}

void ensure_dir(const char *path) {
    struct stat st = {0};
    if (stat(path, &st) == -1) {
        char cmd[MAX_PATH];
        snprintf(cmd, MAX_PATH, "mkdir -p \"%s\"", path);
        system(cmd);
    }
}

void ensure_file(const char *path) {
    FILE *fp = fopen(path, "a");
    if (fp) fclose(fp);
}

void load_config() {
    ensure_dir(CONFIG_DIR);
    FILE *fp = fopen(CONFIG_FILE, "r");
    if (fp == NULL) {
        fp = fopen(CONFIG_FILE, "w");
        if (fp) {
            fprintf(fp, "PLAYER=%s\n", DEFAULT_PLAYER);
            fprintf(fp, "DOWNLOAD_DIR=%s\n", DEFAULT_DOWNLOAD_DIR);
            fclose(fp);
        }
        strcpy(PLAYER, DEFAULT_PLAYER);
        strcpy(DOWNLOAD_DIR, DEFAULT_DOWNLOAD_DIR);
    } else {
        char line[256];
        int p_set = 0, d_set = 0;
        while (fgets(line, sizeof(line), fp)) {
            trim_newline(line);
            if (strncmp(line, "PLAYER=", 7) == 0) {
                strcpy(PLAYER, line + 7);
                p_set = 1;
            } else if (strncmp(line, "DOWNLOAD_DIR=", 13) == 0) {
                strcpy(DOWNLOAD_DIR, line + 13);
                d_set = 1;
            }
        }
        fclose(fp);
        if (!p_set) strcpy(PLAYER, DEFAULT_PLAYER);
        if (!d_set) strcpy(DOWNLOAD_DIR, DEFAULT_DOWNLOAD_DIR);
    }

    ensure_dir(DOWNLOAD_DIR);
    char cut_dir[MAX_PATH], merged_dir[MAX_PATH];
    snprintf(cut_dir, MAX_PATH, "%s/cut", DOWNLOAD_DIR);
    ensure_dir(cut_dir);
    snprintf(merged_dir, MAX_PATH, "%s/merged", DOWNLOAD_DIR);
    ensure_dir(merged_dir);
    ensure_file(HISTORY_FILE);
    ensure_file(FAVORITES_FILE);
}

void save_config() {
    FILE *fp = fopen(CONFIG_FILE, "w");
    if (fp) {
        fprintf(fp, "PLAYER=%s\n", PLAYER);
        fprintf(fp, "DOWNLOAD_DIR=%s\n", DOWNLOAD_DIR);
        fclose(fp);
        printf("Cấu hình đã được lưu.\n");
    } else {
        printf("Lỗi: Không thể lưu cấu hình.\n");
    }
    sleep(1);
}

int command_exists(const char *cmd) {
    char command[MAX_CMD];
    snprintf(command, sizeof(command), "command -v %s >/dev/null 2>&1", cmd);
    return system(command) == 0;
}

void check_dependencies() {
    const char *deps[] = {"ffmpeg", "curl", "grep", "yt-dlp", "fzf", "jq", "awk", "sed", "chafa"};
    int num_deps = 9;
    int missing = 0;

    printf("Kiểm tra các phụ thuộc hệ thống...\n");
    for (int i = 0; i < num_deps; i++) {
        if (!command_exists(deps[i])) {
            printf("THIẾU: %s\n", deps[i]);
            missing = 1;
        }
    }

    if (missing) {
        printf("LỖI: Vui lòng cài đặt các phụ thuộc trên.\n");
        exit(1);
    }
}

void run_popen(const char *cmd, char *output, size_t size) {
    FILE *fp = popen(cmd, "r");
    if (fp == NULL) {
        if(output && size > 0) output[0] = '\0';
        return;
    }
    
    // Clear buffer first
    if(output && size > 0) output[0] = '\0';

    char buffer[1024];
    while (fgets(buffer, sizeof(buffer), fp) != NULL) {
        if (strlen(output) + strlen(buffer) < size - 1) {
            strcat(output, buffer);
        } else {
            break; 
        }
    }
    pclose(fp);
}

// Wrapper đơn giản cho FZF
int run_fzf(const char *input_str, const char *prompt, char *output, size_t out_size, const char *extra_args) {
    char cmd[MAX_CMD];
    char tmp_file[] = "/tmp/anisub_fzf_XXXXXX";
    int fd = mkstemp(tmp_file);
    if (fd == -1) return 0;
    
    if (input_str) {
        write(fd, input_str, strlen(input_str));
    }
    close(fd);

    snprintf(cmd, sizeof(cmd), "cat \"%s\" | fzf --prompt=\"%s\" %s", tmp_file, prompt, extra_args ? extra_args : "");
    
    FILE *fp = popen(cmd, "r");
    if (fp == NULL) {
        unlink(tmp_file);
        return 0;
    }
    
    int selected = 0;
    if (output && out_size > 0) {
        if (fgets(output, out_size, fp) != NULL) {
            trim_newline(output);
            selected = 1;
        }
    }
    
    pclose(fp);
    unlink(tmp_file);
    return selected;
}

/* --- HISTORY & FAVORITES --- */
void add_to_history(const char *anime_name, const char *ep_num, const char *link) {
    char cmd[MAX_CMD];
    snprintf(cmd, MAX_CMD, "sed -i \"/|%s|%s|/d\" \"%s\"", anime_name, ep_num, HISTORY_FILE);
    system(cmd);

    FILE *fp = fopen(HISTORY_FILE, "a");
    if (fp) {
        time_t t = time(NULL);
        struct tm tm = *localtime(&t);
        fprintf(fp, "%04d-%02d-%02d %02d:%02d:%02d|%s|%s|%s\n", 
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
                anime_name, ep_num, link);
        fclose(fp);
    }
}

// Khai báo trước
void play_stream(const char *url, const char *title);

void show_history() {
    struct stat st;
    if(stat(HISTORY_FILE, &st) == -1 || st.st_size == 0) {
        printf("Lịch sử xem trống.\n");
        sleep(2);
        return;
    }

    char output[MAX_BUFFER];
    char cmd_read[MAX_CMD];
    snprintf(cmd_read, MAX_CMD, "tac \"%s\"", HISTORY_FILE);
    
    char *tac_output = malloc(1024 * 512); // Buffer lớn động để tránh stack overflow
    if (!tac_output) return;
    tac_output[0] = '\0';
    
    run_popen(cmd_read, tac_output, 1024 * 512);
    
    if (run_fzf(tac_output, "Lịch sử xem (Enter để xem lại): ", output, sizeof(output), "--delimiter='|' --with-nth=1,2,3")) {
        char *rest = output;
        // Date | Name | Ep | Link
        strtok_r(rest, "|", &rest); // Skip date
        char *anime_name = strtok_r(rest, "|", &rest);
        char *episode_number = strtok_r(rest, "|", &rest);
        char *link = strtok_r(rest, "|", &rest);
        
        if (link && anime_name && episode_number) {
            printf("Đang phát lại: %s - Tập %s...\n", anime_name, episode_number);
            play_stream(link, anime_name);
        }
    }
    free(tac_output);
}

void add_to_favorites(const char *name, const char *slug) {
    char cmd[MAX_CMD];
    snprintf(cmd, MAX_CMD, "grep -q \"|%s$\" \"%s\"", slug, FAVORITES_FILE);
    if (system(cmd) == 0) {
        printf("'%s' đã có trong danh sách yêu thích.\n", name);
    } else {
        FILE *fp = fopen(FAVORITES_FILE, "a");
        if (fp) {
            fprintf(fp, "%s|%s\n", name, slug);
            fclose(fp);
            printf("Đã thêm '%s' vào danh sách yêu thích.\n", name);
        }
    }
    sleep(2);
}

// Returns 1 if selected, 0 otherwise
int show_favorites(char *name_out, char *slug_out) {
    struct stat st;
    if(stat(FAVORITES_FILE, &st) == -1 || st.st_size == 0) {
        printf("Danh sách yêu thích trống.\n");
        sleep(2);
        return 0;
    }

    char *content = malloc(1024 * 100);
    if (!content) return 0;
    content[0] = '\0';
    
    FILE *fp = fopen(FAVORITES_FILE, "r");
    char line[1024];
    while(fgets(line, sizeof(line), fp)) {
        strcat(content, line);
    }
    fclose(fp);

    char output[MAX_BUFFER];
    int res = run_fzf(content, "Anime yêu thích: ", output, sizeof(output), "--delimiter='|' --with-nth=1");
    free(content);

    if (res) {
        // Output format: Name|Slug
        char *tmp_name = strtok(output, "|");
        char *tmp_slug = strtok(NULL, "\n");
        if (tmp_name && tmp_slug) {
            strcpy(name_out, tmp_name);
            strcpy(slug_out, tmp_slug);
            return 1;
        }
    }
    return 0;
}

/* --- API & PLAYBACK --- */
void api_get_episodes_kkphim(const char *slug, char *output_list, size_t size) {
    char cmd[MAX_CMD];
    snprintf(cmd, MAX_CMD, 
        "curl -s \"https://phimapi.com/phim/%s\" | "
        "jq -r 'if .status then .episodes[0].server_data[] | \"\\(.name)|\\(.link_m3u8)\" else empty end'", slug);
    
    run_popen(cmd, output_list, size);
}

void play_stream(const char *url, const char *title) {
    char cmd[MAX_CMD];
    // Kill old player instance if trackable
    snprintf(cmd, MAX_CMD, "killall %s 2>/dev/null", PLAYER);
    system(cmd);

    // Launch player detached
    snprintf(cmd, MAX_CMD, "\"%s\" \"%s\" --no-terminal --profile=sw-fast --audio-display=no --no-keepaspect-window --title=\"Anisub: %s\" >/dev/null 2>&1 & echo $!", PLAYER, url, title);
    
    FILE *fp = popen(cmd, "r");
    if (fp) {
        char pid_str[16];
        if (fgets(pid_str, sizeof(pid_str), fp)) {
            PLAYER_PID = atoi(pid_str);
        }
        pclose(fp);
    }
}

// Tải xuống
void download_video(const char *url, const char *filename) {
    char cmd[MAX_CMD];
    char safe_name[256];
    int j = 0;
    for (int i = 0; filename[i] != '\0' && j < 250; i++) {
        if (isalnum(filename[i]) || filename[i] == ' ' || filename[i] == '.' || filename[i] == '-') {
            safe_name[j++] = filename[i];
        } else {
            safe_name[j++] = '_';
        }
    }
    safe_name[j] = '\0';
    
    char folder_name[128] = "Unknown";
    // Attempt to extract prefix before ' - '
    char *sep = strstr(safe_name, " - ");
    if (sep) {
        size_t len = sep - safe_name;
        if(len > 127) len = 127;
        strncpy(folder_name, safe_name, len);
        folder_name[len] = '\0';
    }

    char final_folder[MAX_PATH];
    snprintf(final_folder, MAX_PATH, "%s/%s", DOWNLOAD_DIR, folder_name);
    
    char mkdir_cmd[MAX_PATH];
    snprintf(mkdir_cmd, MAX_PATH, "mkdir -p \"%s\"", final_folder);
    system(mkdir_cmd);
    
    printf("Đang tải xuống: %s...\n", safe_name);
    
    if (command_exists("yt-dlp")) {
        snprintf(cmd, MAX_CMD, "yt-dlp \"%s\" -o \"%s/%s.mp4\" >/dev/null 2>&1 &", url, final_folder, safe_name);
    } else {
        snprintf(cmd, MAX_CMD, "ffmpeg -i \"%s\" -c copy -bsf:a aac_adtstoasc \"%s/%s.mp4\" -hide_banner -loglevel error &", url, final_folder, safe_name);
    }
    system(cmd);
    printf("Đã bắt đầu tải nền: %s.mp4\n", safe_name);
    sleep(2);
}

void cut_video(const char *input_url, const char *mode) {
    char dest_dir[MAX_PATH];
    snprintf(dest_dir, MAX_PATH, "%s/cut", DOWNLOAD_DIR);
    ensure_dir(dest_dir);
    
    printf("=== CHẾ ĐỘ CẮT VIDEO (Fix lỗi hình ảnh) ===\n");
    printf("Lưu ý: Nhập chính xác thời gian trên trình phát.\n");

    int count = 1;
    if (strcmp(mode, "multi") == 0) {
        printf("Số lượng đoạn cần cắt: ");
        if (scanf("%d", &count) != 1) count = 1;
        while(getchar() != '\n'); // clear buffer
    }

    char start[32], end[32], output[256], cmd[MAX_CMD];
    
    for(int i = 1; i <= count; i++) {
        if(count > 1) printf("--- Đoạn %d ---\n", i);
        printf("Nhập thời gian bắt đầu (VD: 00:10:30): ");
        if (fgets(start, sizeof(start), stdin)) trim_newline(start);
        
        printf("Nhập thời gian kết thúc (VD: 00:11:00): ");
        if (fgets(end, sizeof(end), stdin)) trim_newline(end);
        
        snprintf(output, sizeof(output), "cut_%ld_%d.mp4", time(NULL), i);
        
        printf("Đang xử lý (Re-encoding)...\n");
        snprintf(cmd, MAX_CMD, "ffmpeg -i \"%s\" -ss \"%s\" -to \"%s\" -c:v libx264 -preset fast -crf 23 -c:a aac \"%s/%s\" -hide_banner -loglevel error",
                input_url, start, end, dest_dir, output);
        system(cmd);
        printf("Xong! Lưu tại: %s/%s\n", dest_dir, output);
    }
    sleep(2);
}

void merge_videos() {
    char cut_dir[MAX_PATH];
    snprintf(cut_dir, MAX_PATH, "%s/cut", DOWNLOAD_DIR);
    
    DIR *d = opendir(cut_dir);
    if (!d) {
        printf("Thư mục cut trống hoặc không tồn tại (%s).\n", cut_dir);
        sleep(2);
        return;
    }
    closedir(d);

    char output_fzf[MAX_BUFFER];
    char cmd[MAX_CMD];
    
    // List file
    snprintf(cmd, MAX_CMD, "find \"%s\" -maxdepth 1 -name \"*.mp4\" | sed 's|.*/||'", cut_dir);
    char file_list[MAX_BUFFER * 2]; file_list[0] = '\0';
    run_popen(cmd, file_list, sizeof(file_list));

    if (strlen(file_list) == 0) {
        printf("Thư mục trống.\n");
        sleep(2);
        return;
    }

    // Logic giả lập FZF multi-select phức tạp với C, dùng system hack
    char list_txt[MAX_PATH];
    snprintf(list_txt, MAX_PATH, "%s/merge_list.txt", cut_dir);
    
    char tmp_in[] = "/tmp/anisub_in_XXXXXX"; 
    int fd = mkstemp(tmp_in);
    if (fd == -1) return;
    write(fd, file_list, strlen(file_list));
    close(fd);
    
    // Use FZF to filter files
    snprintf(cmd, MAX_CMD, "cat \"%s\" | fzf -m --prompt=\"Chọn file để ghép > \"", tmp_in);
    FILE *fp_fzf = popen(cmd, "r");
    if (!fp_fzf) { unlink(tmp_in); return; }

    FILE *fp_list = fopen(list_txt, "w");
    if (!fp_list) { pclose(fp_fzf); unlink(tmp_in); return; }

    char sel_line[256];
    int has_file = 0;
    while(fgets(sel_line, sizeof(sel_line), fp_fzf)) {
        trim_newline(sel_line);
        // Định dạng file list cho ffmpeg concat demuxer: file 'path/to/file'
        fprintf(fp_list, "file '%s/%s'\n", cut_dir, sel_line);
        has_file = 1;
    }
    pclose(fp_fzf);
    fclose(fp_list);
    unlink(tmp_in);

    if (!has_file) {
        remove(list_txt);
        return;
    }

    char out_vid[64];
    snprintf(out_vid, sizeof(out_vid), "merged_%ld.mp4", time(NULL));
    char merged_dir[MAX_PATH];
    snprintf(merged_dir, MAX_PATH, "%s/merged", DOWNLOAD_DIR);
    ensure_dir(merged_dir);

    printf("Đang ghép video...\n");
    snprintf(cmd, MAX_CMD, "ffmpeg -f concat -safe 0 -i \"%s\" -c copy \"%s/%s\" -hide_banner -loglevel error", list_txt, merged_dir, out_vid);
    system(cmd);
    
    remove(list_txt);
    printf("Xong! Lưu tại: %s/%s\n", merged_dir, out_vid);
    sleep(3);
}

// Logic helper tìm tập tiếp theo
int get_adjacent_ep(const char *current_name, const char *raw_list, const char *mode, char *res_name, char *res_link) {
    char *dup = strdup(raw_list);
    char *lines[1000]; // Limit episodes in memory logic
    int count = 0;
    
    char *ctx;
    char *line = strtok_r(dup, "\n", &ctx);
    while (line && count < 1000) {
        lines[count++] = line;
        line = strtok_r(NULL, "\n", &ctx);
    }
    
    int curr_idx = -1;
    for(int i = 0; i < count; i++) {
        char n[128];
        if (sscanf(lines[i], "%127[^|]", n) == 1) {
             if (strcmp(n, current_name) == 0) {
                curr_idx = i;
                break;
            }
        }
    }

    int target_idx = -1;
    if (curr_idx != -1) {
        if (strcmp(mode, "next") == 0) target_idx = curr_idx + 1;
        else target_idx = curr_idx - 1;
    }

    int ret = 0;
    if (target_idx >= 0 && target_idx < count) {
        char *target = lines[target_idx];
        char *sep = strchr(target, '|');
        if (sep) {
            *sep = '\0';
            strcpy(res_name, target);
            strcpy(res_link, sep + 1);
            ret = 1;
        }
    }

    free(dup);
    return ret;
}

// Hàm quản lý playback loop
void manage_playing(const char *anime_name, const char *start_ep, const char *start_link, const char *ep_list, const char *slug) {
    char cur_ep[128], cur_link[MAX_CMD];
    strcpy(cur_ep, start_ep);
    strcpy(cur_link, start_link);

    int running = 1;
    play_stream(cur_link, anime_name);
    
    while(running) {
        // Check player status
        if (PLAYER_PID != -1 && kill(PLAYER_PID, 0) == -1) {
            // Player ended
             printf("\nĐã xem xong: %s - %s\n", anime_name, cur_ep);
             
             char next_name[128], next_link[MAX_CMD];
             char menu[1024];
             if (get_adjacent_ep(cur_ep, ep_list, "next", next_name, next_link)) {
                 snprintf(menu, sizeof(menu), "▶ Phát tiếp: %s\n🔄 Xem lại tập này\n🔙 Menu chính", next_name);
             } else {
                 snprintf(menu, sizeof(menu), "🔄 Xem lại tập này\n🔙 Menu chính");
             }
             
             char act[128];
             run_fzf(menu, "Xong! Chọn: ", act, sizeof(act), "");
             
             if (strstr(act, "Phát tiếp")) {
                strcpy(cur_ep, next_name); strcpy(cur_link, next_link);
                play_stream(cur_link, anime_name);
                add_to_history(anime_name, cur_ep, cur_link);
                continue;
             } else if (strstr(act, "Xem lại")) {
                 play_stream(cur_link, anime_name);
                 continue;
             } else {
                 break;
             }
        }

        // Menu khi player đang chạy
        char menu[] = "⏭ Tiếp theo\n⏮ Trước đó\n📜 Chọn tập khác\n⬇ Tải tập này\n✂ Cắt Video (1 lần)\n✂✂ Cắt Video (Multi)\n🧬 Ghép Video\n❤️ Yêu Thích\n🔙 Quay lại";
        char prompt[256]; snprintf(prompt, sizeof(prompt), "Đang phát [%s] > ", cur_ep);
        
        char action[128];
        if(!run_fzf(menu, prompt, action, sizeof(action), "")) continue; // No selection or Esc

        if (strstr(action, "Tiếp theo")) {
             char n[128], l[MAX_CMD];
             if(get_adjacent_ep(cur_ep, ep_list, "next", n, l)) {
                 strcpy(cur_ep, n); strcpy(cur_link, l);
                 add_to_history(anime_name, cur_ep, cur_link);
                 play_stream(cur_link, anime_name);
             } else printf("Đã là tập cuối.\n");
        } else if (strstr(action, "Trước đó")) {
             char n[128], l[MAX_CMD];
             if(get_adjacent_ep(cur_ep, ep_list, "prev", n, l)) {
                 strcpy(cur_ep, n); strcpy(cur_link, l);
                 add_to_history(anime_name, cur_ep, cur_link);
                 play_stream(cur_link, anime_name);
             } else printf("Đây là tập đầu.\n");
        } else if (strstr(action, "Chọn tập khác")) {
            char out[MAX_CMD];
            if(run_fzf(ep_list, "Chọn tập: ", out, sizeof(out), "--delimiter='|' --with-nth=1")) {
                char *sep = strchr(out, '|');
                if(sep) {
                    *sep = '\0';
                    strcpy(cur_ep, out);
                    strcpy(cur_link, sep+1);
                    add_to_history(anime_name, cur_ep, cur_link);
                    play_stream(cur_link, anime_name);
                }
            }
        } else if (strstr(action, "Tải tập này")) {
            char dl_name[256]; snprintf(dl_name, 256, "%s - Tap %s", anime_name, cur_ep);
            download_video(cur_link, dl_name);
        } else if (strstr(action, "Cắt Video (1 lần)")) {
            cut_video(cur_link, "single");
        } else if (strstr(action, "Cắt Video (Multi)")) {
            cut_video(cur_link, "multi");
        } else if (strstr(action, "Ghép Video")) {
            merge_videos();
        } else if (strstr(action, "Yêu Thích")) {
            add_to_favorites(anime_name, slug);
        } else if (strstr(action, "Quay lại")) {
            char killcmd[64]; snprintf(killcmd, 64, "killall %s 2>/dev/null", PLAYER);
            system(killcmd);
            break;
        }
    }
}

/* --- MAIN FEATURES --- */

void menu_api_search() {
    char sel_line[MAX_BUFFER];
    
    // Command fzf kết hợp bash logic để search & preview ảnh
    const char *fzf_logic = 
        "fzf --disabled --prompt=\"Gõ tên Anime: \" --header=\"(Nhập >= 2 ký tự)\" "
        "--bind \"change:reload:query={q}; if [ \\${#query} -ge 2 ]; then "
        "encoded_q=\\$(echo \\\"\\$query\\\" | sed 's/ /%20/g'); "
        "curl -s \\\"https://phimapi.com/v1/api/tim-kiem?keyword=\\$encoded_q&limit=20\\\" | "
        "jq -r 'if .status == \\\"success\\\" then .data.APP_DOMAIN_CDN_IMAGE as \\$dom | .data.items[] | \\\"\\(.name) (\\(.year))|\\(.slug)|\\(\\$dom)/\\(.poster_url)\\\" else \\\"Không có dữ liệu...\\\" end'; "
        "else echo 'Vui lòng nhập tên anime...'; fi\" "
        "--delimiter='|' --with-nth=1 "
        "--preview \"echo {} | cut -d'|' -f3 | xargs -I {} curl -s {} | chafa -s 40x20 - 2>/dev/null\" "
        "--preview-window=right:40%:wrap";
        
    FILE *fp = popen(fzf_logic, "r");
    if (fp && fgets(sel_line, sizeof(sel_line), fp)) {
        trim_newline(sel_line);
        // Name|Slug|Poster
        char *anime_name = strtok(sel_line, "|");
        char *slug = strtok(NULL, "|");
        
        if (anime_name && slug && !strstr(anime_name, "Không có")) {
             // 1MB buffer list episodes
             char *ep_buf = malloc(1024 * 1024); 
             if(ep_buf) {
                ep_buf[0]='\0';
                api_get_episodes_kkphim(slug, ep_buf, 1024*1024);
                
                if (strlen(ep_buf) > 10) {
                     char out[MAX_CMD];
                     char prmpt[256]; snprintf(prmpt, 256, "[%s] Chọn tập > ", anime_name);
                     if (run_fzf(ep_buf, prmpt, out, sizeof(out), "--delimiter='|' --with-nth=1")) {
                          char *e_name = strtok(out, "|");
                          char *e_link = strtok(NULL, "\n");
                          add_to_history(anime_name, e_name, e_link);
                          manage_playing(anime_name, e_name, e_link, ep_buf, slug);
                     }
                } else {
                    printf("Lỗi tải danh sách tập.\n"); sleep(2);
                }
                free(ep_buf);
             }
        }
    }
    if (fp) pclose(fp);
}

void menu_settings() {
    char menu[] = "Đổi trình phát\nĐổi thư mục tải\nQuay lại";
    char sel[128];
    while(1) {
        char dir_show[64];
        if (strlen(DOWNLOAD_DIR) > 20) snprintf(dir_show, 64, "...%s", &DOWNLOAD_DIR[strlen(DOWNLOAD_DIR)-20]);
        else strcpy(dir_show, DOWNLOAD_DIR);

        char prompt[256];
        snprintf(prompt, 256, "Settings (Player: %s | Dir: %s) > ", PLAYER, dir_show);
        
        if (!run_fzf(menu, prompt, sel, sizeof(sel), "")) break;

        if (strstr(sel, "Đổi trình phát")) {
            printf("Nhập tên player (vd mpv, vlc): ");
            char inp[64];
            if(scanf("%s", inp)) {
                 if (command_exists(inp)) strcpy(PLAYER, inp);
                 else printf("Không tìm thấy lệnh này.\n");
            }
            while(getchar() != '\n'); 
        } else if (strstr(sel, "Đổi thư mục")) {
             printf("Nhập đường dẫn tuyệt đối: ");
             char inp[MAX_PATH];
             if(scanf("%s", inp)) {
                 strcpy(DOWNLOAD_DIR, inp);
             }
             while(getchar() != '\n');
        } else break;
        save_config();
    }
}

int main(int argc, char **argv) {
    #ifdef SIGPIPE
    signal(SIGPIPE, SIG_IGN);
    #endif

    setup_paths();
    check_dependencies();
    load_config();

    while(1) {
        system("clear");
        printf("=== ANISUB CLI (C-Version) ===\n");
        char menu[] = "🔎 Tìm kiếm Anime (KKPhim)\n📂 Xem từ Local Anidata (Không implement trong bản demo)\n📜 Lịch sử xem\n⭐ Danh sách yêu thích\n⚙️ Cài đặt\n🚪 Thoát";
        char sel[128];
        
        if (!run_fzf(menu, "Menu > ", sel, sizeof(sel), "")) break;

        if (strstr(sel, "Tìm kiếm")) menu_api_search();
        else if (strstr(sel, "Lịch sử")) show_history();
        else if (strstr(sel, "Yêu thích")) {
             char n[128], s[128];
             if (show_favorites(n, s)) {
                 char *ep_buf = malloc(1024*500);
                 if(ep_buf) {
                    api_get_episodes_kkphim(s, ep_buf, 1024*500);
                    if(strlen(ep_buf)>5) {
                        char out[MAX_CMD];
                        if (run_fzf(ep_buf, "Chọn tập: ", out, sizeof(out), "--delimiter='|' --with-nth=1")) {
                            char *e = strtok(out, "|"); 
                            char *l = strtok(NULL, "\n");
                            manage_playing(n, e, l, ep_buf, s);
                        }
                    }
                    free(ep_buf);
                 }
             }
        }
        else if (strstr(sel, "Cài đặt")) menu_settings();
        else if (strstr(sel, "Thoát")) break;
    }

    return 0;
}
