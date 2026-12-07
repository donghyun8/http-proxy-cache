/////////////////////////////////////////////////////////////////////////
// File Name   : proxy_cache.c                                         //
// Date        : 2025/04/10                                            //
// OS          : Ubuntu 20.04.6 Desktop 64bits                         //
// Author      : Shin Dong Hyun                                        //
// Student ID  : 2019323043                                            //
// ------------------------------------------------------------------- //
// Title       : System Programming Assignment #1-2 (proxy server)     //
// Description :                                                       //
//   사용자로부터 입력받은 URL을 SHA1 해시로 변환하고,                 //
//   홈 디렉토리 하위 "/cache" 폴더 내에 해시 값을 기반으로            //
//   디렉토리 및 파일을 생성하여 캐싱                                  //
//   opendir, readdir 을 통해 dirent를 순회하며 캐시 hit/miss를 판단   //
//   각 동작 내용을 logfile에 저장
/////////////////////////////////////////////////////////////////////////

#include <sys/types.h>    // getuid(), mkdir(), getpid(), getppid(), fork()
#include <sys/stat.h>     // mkdir(), umask()
#include <unistd.h>       // getpwuid(), getuid(), write(), getpid(), getppid(), fork()
#include <pwd.h>          // struct passwd, getpwuid()
#include <string.h>       // strcpy, strcat, strcmp, strncpy
#include <stdio.h>        // printf, perror, scanf, snprintf
#include <openssl/sha.h>  // SHA1()
#include <fcntl.h>        // open(),  플래그
#include <stdlib.h>       // exit()
#include <errno.h>        // errno
#include <time.h>         // time(), localtime() strftime()
#include <dirent.h>       // opendir(), readdir()


/////////////////////////////////////////////////////////////////////////
// sha1_hash                                                           //
// =================================================================== //
// Input :  char* input_url -> URL 문자열                              //
//          char* hashed_url -> 변환된 SHA1 해시 문자열 저장 위치      //
// Output:  char* -> hashed_url 반환                                   //
// Purpose: 주어진 URL을 SHA1 해시하여 40자리의 16진수 문자열로 변환   //
/////////////////////////////////////////////////////////////////////////
char *sha1_hash(char *input_url, char *hashed_url) 
{
    unsigned char hashed_160bits[20];        // SHA1은 20바이트(160비트)
    char hashed_hex[41];                     // 16진수로 표현 시 40글자 + 널문자
    int i;

    SHA1((unsigned char*)input_url, strlen(input_url), hashed_160bits); // SHA1 해시 계산

    for(i = 0; i < 20; i++)                                          
        sprintf(hashed_hex + i*2, "%02x", hashed_160bits[i]);       // 각 바이트를 2자리 16진수로 변환

    hashed_hex[40] = '\0';                                           // 문자열 끝에 NULL 추가
    strcpy(hashed_url, hashed_hex);                                 // 결과를 hashed_url로 복사

    return hashed_url;
}

/////////////////////////////////////////////////////////////////////////
// getHomeDir                                                          //
// =================================================================== //
// Input :  char* home -> 홈 디렉토리 경로를 저장할 문자열 버퍼        //
// Output:  char* -> home 반환                                         //
// Purpose: 현재 사용자의 홈 디렉토리 경로를 얻어 문자열로 반환        //
/////////////////////////////////////////////////////////////////////////
char *getHomeDir(char *home)
{
    struct passwd *user_info = getpwuid(getuid());                  // 현재 UID의 사용자 정보 가져오기
    if (user_info == NULL)                                          // 에러 처리
    {                                    
        perror("getpwuid failed");
        exit(1);
    }

    if (strlen(user_info->pw_dir) + 1 >= 256)                       // 길이 초과 체크
    { 
        fprintf(stderr, "홈 디렉토리 경로가 너무 깁니다.\n");
        exit(1);
    }

    strcpy(home, user_info->pw_dir);                                // 홈 디렉토리 경로 복사
    return home;
}

/////////////////////////////////////////////////////////////////////////
// main                                                                //
// =================================================================== //
// Input :  없음                                                       //
// Output: int -> 프로그램 종료 시 0 반환                              //
// Purpose: 사용자로부터 URL을 입력받아 SHA1 해시값으로 변환 후,       //
//          홈 디렉토리 하위 "/cache/[앞3자리]/[뒤37자리]" 경로에      // 
//          디렉토리와 파일을 생성하여 URL 캐싱을 수행                 //
//          파일 생성 과정에서 파일이 이미 존재하는지                  //
//          여부를 opendir(), readdir()을 활용해서 캐시hit/miss        //
//          hit, miss 여부와 terminated 시 runtime 등을                //
//          디버그 파일에 저장                                         //
//          "bye" 입력 시 반복 종료                                    //
/////////////////////////////////////////////////////////////////////////

int main()
{
    time_t server_start = time(NULL);   // main process 시작 시간   
    time_t server_end;                  // main process 종료 시간
    int sub_process_count = 0;          // 서브 프로세스 카운트

    const char* logdir = "/logfile";    // 로그 파일 디렉토리 이름
    char log_addr[256];                  // 로그 파일 디렉토리 경로
    int hit = 0;                         // hit 카운트
    int miss = 0;                        // miss 카운트

    char input_url[256];                // 사용자 입력 URL 저장
    char hashed_url[41];                // SHA1 해시 결과 저장
    char home[256];                     // 홈 디렉토리 + "/cache"
    char temp_addr[512];               // 디렉토리 경로 저장
    const char *subdir = "/cache";     // 하위 디렉토리 

    getHomeDir(home);                    // 홈 디렉토리 경로 가져오기
    getHomeDir(log_addr);                // log파일 주소용 홈 경로 가져오기
    strcat(log_addr, logdir);            // "/logfile" 추가
    strcat(home, subdir);                // "/cache" 추가
    umask(0000);                         // 권한 제한 없음

    // cache 디렉토리 생성
    if (mkdir(home, 0777) == -1 && errno != EEXIST)
    {
        // 디렉토리 생성 및 에러 확인
        perror("mkdir 실패");
        exit(1);
    }

    // logfile 디렉토리 생성
    if (mkdir(log_addr, 0777) == -1 && errno != EEXIST)
    {
        // 디렉토리 생성 및 에러 확인
        perror("mkdir 실패");
        exit(1);
    }

    // logfile.txt 생성
    strcat(log_addr, "/logfile.txt");

    char cmd[100];
    pid_t pid;
    int status;
    printf("[%d]input CMD> ", getpid());
    
    if (scanf("%99s", cmd) != 1)
    {
        // 입력 오류 처리 
        fprintf(stderr, "명령어 입력 오류.\n");
        exit(1);
    }

    while (strcmp(cmd, "quit") != 0)
    {
        if (strcmp(cmd, "connect") == 0)
        {
            if ((pid = fork()) < 0)
            {
                fprintf(stderr, "fork error");
                exit(1);
            }
            else if (pid == 0)
            {
                time_t start = time(NULL);          // 프로그램 시작 시간, 자식프로세스 안으로 옮김
                time_t end;                         // 프로그램 종료 시간
                
                // 로그 파일 open, fd 복사되지 않도록 자식프로세스 안으로 옮김
                int log_fd = open(log_addr, O_CREAT | O_RDWR | O_APPEND, 0777);
                if (log_fd == -1)
                {
                    perror("파일 생성 실패");
                    exit(1);
                }
                while (1)
                {
                    printf("[%d]input URL> ", getpid());
                    if (scanf("%255s", input_url) != 1)
                    {
                        // 입력 실패 체크
                        fprintf(stderr, "입력 오류\n");
                        continue;
                    }
                    time_t input_url_t = time(NULL);                             // 시작 시간 time_t
                    struct tm* input_url_tm = localtime(&input_url_t);           // 시작 시간 time_t -> localtime tm으로 변환

                    if (strcmp(input_url, "bye") == 0)                           // 종료 조건
                        break;

                    sha1_hash(input_url, hashed_url);                            // URL → SHA1 해시 문자열

                    char temp_front[4];                                          // 앞 3글자 저장
                    char temp_back[38];                                          // 뒤 37글자 저장

                    strncpy(temp_front, hashed_url, 3);                          // 해시 앞 3글자 복사
                    temp_front[3] = '\0';                                        // NULL 종료

                    strncpy(temp_back, hashed_url + 3, 37);                      // 나머지 37글자 복사
                    temp_back[37] = '\0';                                        // NULL 종료

                    // 디렉토리 경로 생성
                    if (snprintf(temp_addr, sizeof(temp_addr), "%s/%s", home, temp_front) >= sizeof(temp_addr))
                    {
                        fprintf(stderr, "디렉토리 경로가 너무 깁니다.\n");
                        continue;
                    }

                    if (mkdir(temp_addr, 0777) == -1 && errno != EEXIST)
                    {
                        // 디렉토리 생성
                        perror("mkdir (hash 앞 3자리) 실패");
                        continue;
                    }

                    // 파일 경로 생성: home/cache/temp_front/ temp_back
                    char full_path[1024];
                    if (snprintf(full_path, sizeof(full_path), "%s/%s", temp_addr, temp_back) >= (int)sizeof(full_path))
                    {
                        fprintf(stderr, "파일 경로가 너무 깁니다.\n");
                        continue;
                    }

                    // opendir(), readdir()를 이용하여 temp_addr 디렉토리 내에 temp_back 파일이 있는지 확인
                    int isHit = 0;
                    DIR* dir = opendir(temp_addr);
                    if (dir == NULL)
                    {
                        perror("opendir() 실패");
                        continue;  // 자식프로세스이므로 기존 exit에서 continue로 변경
                    }
                    struct dirent* entry;
                    while ((entry = readdir(dir)) != NULL)
                    {
                        // "."와 ".."는 무시
                        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
                            continue;
                        if (strcmp(entry->d_name, temp_back) == 0)  // 캐시 파일명이 일치하면 HIT
                        {
                            isHit = 1;
                            break;
                        }
                    }
                    closedir(dir);

                    int fd;
                    char log_str[300];  // logfile에 쓰기 위한 문자열을 저장하는 용도

                    if (isHit)
                    {
                        // HIT이면, 존재하는 파일을 open() (쓰기 모드)
                        fd = open(full_path, O_WRONLY, 0777);
                        if (fd == -1)
                        {
                            perror("파일 열기 실패 (HIT)");
                            continue;
                        }
                        hit++;

                        // 로그 기록: [hit]디렉토리/파일-[날짜] 
                        sprintf(log_str, "[Hit]%s/%s-[%d/%d/%d, %d:%d:%d]\n",
                            temp_front, temp_back,
                            input_url_tm->tm_year + 1900, input_url_tm->tm_mon + 1, input_url_tm->tm_mday,
                            input_url_tm->tm_hour, input_url_tm->tm_min, input_url_tm->tm_sec);
                        write(log_fd, log_str, strlen(log_str));

                        // 로그 기록: [hit]URL 
                        sprintf(log_str, "[Hit]%s\n", input_url);
                        write(log_fd, log_str, strlen(log_str));
                    }
                    else
                    {
                        // MISS면, 파일이 없으므로 파일 생성
                        fd = open(full_path, O_CREAT | O_WRONLY, 0777);
                        if (fd == -1)
                        {
                            perror("파일 생성 실패 (MISS)");
                            continue;
                        }
                        miss++;
                        // 로그 기록: [MISS]URL-[날짜] 
                        sprintf(log_str, "[Miss]%s-[%d/%d/%d, %d:%d:%d]\n",
                            input_url,
                            input_url_tm->tm_year + 1900, input_url_tm->tm_mon + 1, input_url_tm->tm_mday,
                            input_url_tm->tm_hour, input_url_tm->tm_min, input_url_tm->tm_sec);
                        write(log_fd, log_str, strlen(log_str));
                    }

                    close(fd);  // 파일 닫기

                }

                end = time(NULL);                                               // 종료시간 측정
                time_t diff = end - start;                                      // 종료시간 - 시작시간으로 실행시간 diff 측정

                // 실행 시간(diff) -> 초, 분, 시, 일 단위로 변환
                int sec = diff % 60;                                            // 60으로 나눈 나머지로 초를 먼저 구함
                diff /= 60;                                                     // diff를 60으로 나눠줌

                int min = 0;
                int hour = 0;
                int day = 0;

                // 위 초를 구하는 과정을 반복해서 분을 구하고
                // 시간 단위로 diff를 변환 후, 24로 나눈 나머지를 시간으로 저장, 몫을 일로 저장
                if (diff != 0)
                {
                    min = diff % 60;
                    diff /= 60;
                }
                if (diff != 0)
                {
                    hour = diff % 24;
                    diff /= 24;
                    day = diff;
                }

                char terminated_str[100];                                        // 종료 로그 메시지

                // 실행 시간의 단위(일, 시간, 분, 초)에 따라 로그 메시지를 구성
                if (day > 0)
                {
                    sprintf(terminated_str, "[Terminated] run time: %d day %d hour %d min %d sec. #request hit: %d, miss: %d\n", day, hour, min, sec, hit, miss);
                }
                else if (hour > 0)
                {
                    sprintf(terminated_str, "[Terminated] run time: %d hour %d min %d sec. #request hit: %d, miss: %d\n", hour, min, sec, hit, miss);
                }
                else if (min > 0)
                {
                    sprintf(terminated_str, "[Terminated] run time: %d min %d sec. #request hit: %d, miss: %d\n", min, sec, hit, miss);
                }
                else
                {
                    sprintf(terminated_str, "[Terminated] run time: %d sec. #request hit: %d, miss: %d\n", sec, hit, miss);
                }

                //로그파일에 추가
                write(log_fd, terminated_str, strlen(terminated_str));
                // 로그 파일 디스크립터 닫기
                close(log_fd);
                exit(0); // 자식 프로세스 종료
            }

            // main process 동작
            sub_process_count++;                // 서브 프로세스 카운트 중가
            if ((pid = waitpid(pid, &status, 0)) < 0)
                fprintf(stderr, "waitpid error\n");

        }
        else
        {
            printf("Wrong CMD!");
        }

        printf("[%d]input CMD> ", getpid());
        
        if (scanf("%99s", cmd) != 1)
        {
            // 입력 오류 처리
            fprintf(stderr, "명령어 입력 오류\n");
            exit(1);
        }
    }

    server_end = time(NULL);                                        // 서버 종료시간 측정
    time_t diff = server_end - server_start;                                      // 종료시간 - 시작시간으로 실행시간 diff 측정

    // 실행 시간(diff) -> 초, 분, 시, 일 단위로 변환
    int sec = diff % 60;                                            // 60으로 나눈 나머지로 초를 먼저 구함
    diff /= 60;                                                     // diff를 60으로 나눠줌

    int min = 0;
    int hour = 0;
    int day = 0;

    // 위 초를 구하는 과정을 반복해서 분을 구하고
    // 시간 단위로 diff를 변환 후, 24로 나눈 나머지를 시간으로 저장, 몫을 일로 저장
    if (diff != 0)
    {
        min = diff % 60;
        diff /= 60;
    }
    if (diff != 0)
    {
        hour = diff % 24;
        diff /= 24;
        day = diff;
    }

    char server_terminated_str[100];                                        // 서버 종료 로그 메시지

    // 실행 시간의 단위(일, 시간, 분, 초)에 따라 로그 메시지를 구성
    if (day > 0)
    {
        sprintf(server_terminated_str, "**SERVER** [Terminated] run time: %d day %d hour %d min %d sec. #sub process: %d\n", day, hour, min, sec, sub_process_count);
    }
    else if (hour > 0)
    {
        sprintf(server_terminated_str, "**SERVER** [Terminated] run time: %d hour %d min %d sec. #sub process: %d\n", hour, min, sec, sub_process_count);
    }
    else if (min > 0)
    {
        sprintf(server_terminated_str, "**SERVER** [Terminated] run time: %d min %d sec. #sub process: %d\n", min, sec, sub_process_count);
    }
    else
    {
        sprintf(server_terminated_str, "**SERVER** [Terminated] run time: %d sec. #sub process: %d\n", sec, sub_process_count);
    }

    int log_fd = open(log_addr, O_CREAT | O_RDWR | O_APPEND, 0777);
    if (log_fd == -1)
    {
        perror("파일 생성 실패");
        exit(1);
    }

    //로그파일에 추가
    write(log_fd, server_terminated_str, strlen(server_terminated_str));
    // 로그 파일 디스크립터 닫기
    close(log_fd);

    return 0;
}
