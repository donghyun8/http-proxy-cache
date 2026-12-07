/////////////////////////////////////////////////////////////////////////
// File Name   : proxy_cache.c                                         //
// Date        : 2025/05/08                                            //
// OS          : Ubuntu 20.04.6 Desktop 64bits                         //
// Author      : Shin Dong Hyun                                        //
// Student ID  : 2019323043                                            //
// ------------------------------------------------------------------- //
// Title       : System Programming Assignment #2-2 (proxy server)     //
// Description :                                                       //
//      - 웹 브라우저의 HTTP GET 요청을 수신하여 캐싱하는 프로그램     //
//      - 웹 브라우저로부터 연결 요청을 수락하면 자식 프로세스 생성    //
//      - 자식 프로세스 동작                                           //
//        * HTTP GET 요청 메시지 수신                                  //
//        * 요청 메시지에서 URL 추출 후, SHA1 해시 생성                //
//        * 생성된 해시값 기반 캐싱 여부 확인(HIT/MISS 판별)           //
//        * HIT/MISS 결과에 따른 HTTP response messeage 생성           //
//        * HIT/MISS 결과, 요청 URL, PID, 시간 등 로그 기록            //
//        * response data, header를 전송                               //
//        * 통신 종료 -> 자식프로세스는 종료 로그를 기록               //
//      - 부모 프로세스는 SIGCHLD 시그널 핸들러로 좀비 프로세스 방지   //
///////////////////////////////////////////////////////////////////////// 


#include <sys/socket.h>   // socket(), bind(), listen(), accept() 등 소켓 관련 함수
#include <netinet/in.h>   // sockaddr_in 구조체 정의, htons(), htonl()
#include <signal.h>       // signal()
#include <arpa/inet.h>    // inet_ntop(), inet_addr() 
#include <sys/types.h>    // pid_t 등 다양한 데이터 타입
#include <sys/stat.h>     // mkdir(), umask()
#include <unistd.h>       // getpwuid(), getuid(), write(), getpid(), getppid(), fork(), alarm()
#include <pwd.h>          // struct passwd, getpwuid()
#include <string.h>       // strcpy, strcat, strcmp, strncpy
#include <stdio.h>        // printf, perror, scanf, snprintf
#include <openssl/sha.h>  // SHA1()
#include <fcntl.h>        // open(),  플래그
#include <stdlib.h>       // exit()
#include <errno.h>        // errno
#include <time.h>         // time(), localtime() strftime()
#include <dirent.h>       // opendir(), readdir()
#include <wait.h>         // waitpid(), wait()
#include <netdb.h>        // gethostbyname()

#define BUFFSIZE 1024
#define PORTNO   39999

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
// handler                                                             //
// =================================================================== //
// Input :  없음                                                       //
// Output:  void(없음)                                                 //
// Purpose: SIGCHLD 시그널을 처리, 자식프로세스가 종료될 때            //
//          SIGCHLD 시그널을 받으면, 이 함수가 호출되어 종료           //
//          자식프로세스를 정리하여 좀비 프로세스를 방지               //
//          While로 waitpid를 처리하여 여러 signal 처리할 수 있게 동작 //         
/////////////////////////////////////////////////////////////////////////
static void handler()
{
    pid_t pid;
    int status;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0);
}

static void time_handler(int signo)
{
    printf("==========응답 없음==========\n");
}


/////////////////////////////////////////////////////////////////////////
// main                                                                //
// =================================================================== //
// Input :  없음                                                       //
// Output: int -> 프로그램 종료 시 0 반환 (정상 종료 시)               //
// Purpose: - 소켓 생성, 바인딩, 리스닝 등 서버 초기 설정 수행         //
//          - 홈 디렉토리 하위에 캐시(~/cache) 및 로그(~/logfile)      //
//            디렉토리 생성                                            //
//          - SIGCHLD 시그널 핸들러(handler) 등록                      //
//          - 무한 루프 내에서 클라이언트 연결 요청을 accept           //
//          - 연결 수락 시 fork()를 통해 자식 프로세스 생성            //
//          - 부모 프로세스는 다음 연결 요청을 계속 대기               //
//          - 자식 프로세스:                                           //
//              * 리스닝 소켓(socket_fd) 닫고 클라이언트와 통신 시작   //
//              * 클라이언트로부터 HTTP GET 요청 read                  //
//              * 읽은 내용에서 URL을 추출                             //
//              * URL을 SHA1 해시하여 캐시 경로 생성                   //
//              * opendir/readdir로 캐시 파일 존재 여부(HIT/MISS) 확인 //
//              * HIT/MISS 결과에 따라 response data 생성              //
//              * HIT/MISS 로그 및 URL 정보를 로그 파일에 기록         //
//              * response data, response header write                 //
//              * 통신 종료 시 실행 시간, 총 HIT/MISS 수 로그 기록 후  //
//                exit(0)                                              //
//          - 종료된 자식 프로세스는 SIGCHLD 핸들러에서 waitpid로 정리 //
/////////////////////////////////////////////////////////////////////////

int main()
{
    struct sockaddr_in server_addr, client_addr; // 서버, 클라이언트의 주소 정보를 담는 구조체
    int socket_fd, client_fd;                    // 서버 소켓, 클라이언트 소켓 fd
    int len, len_out;                            // 주소 구조체 크기(len), 입출력 바이트 수(len_out)
    int state;                                   // 상태 체크 변수 
    char buf[BUFFSIZE];                          // 클라이언트로부터 수신한 데이터를 저장할 버퍼
    pid_t pid;                                   // fork() 반환값을 저장할 프로세스 ID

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
    const char* subdir = "/cache";     // 하위 디렉토리 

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

    // logfile.txt 생성위한 path
    strcat(log_addr, "/logfile.txt");

    // 소켓 생성
    if ((socket_fd = socket(PF_INET, SOCK_STREAM, 0)) < 0)
    {
        // 실패 시 오류 메시지 출력 후 종료
        printf("Server : Can't open stream socket\n");
        return 0;
    }

    // sever_addr 구조체 초기화 및 설정
    bzero((char*)&server_addr, sizeof(server_addr));      // 구조체 0으로 초기화
    server_addr.sin_family = AF_INET;                     // IPv4
    server_addr.sin_addr.s_addr = htonl(INADDR_ANY);      // 호스트 바이트 순서를 네트워크 바이트 순서로 변경
    server_addr.sin_port = htons(PORTNO);                 // 호스트 바이트 순서를 네트워크 바이트 순서로 변경

    // 소켓에 IP, 포트 바인딩
    if (bind(socket_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0)
    {
        // 실패시 오류 메시지 출력, 소켓 닫고 종료
        printf("Server : Can't bind local address\n");
        close(socket_fd);
        return 0;
    }

    // 연결 요청 대기 큐 size 5로 리스닝 상태로 전환
    listen(socket_fd, 5); 

    // SIGCHLD에 대해서 handler 함수가 호출될 수 있도록 등록
    signal(SIGCHLD, (void*)handler);

    signal(SIGALRM, time_handler);

    // client 요청 처리 loop
    while (1)
    {
        // 클라이언트 주소 저장할 구조체 초기화
        bzero((char*)&client_addr, sizeof(client_addr));
        len = sizeof(client_addr); // accept에 전달할 구조체 크기

        // 클라이언트 연결 accept
        client_fd = accept(socket_fd, (struct sockaddr*)&client_addr, &len); 

        // accept 실패 처리
        if (client_fd < 0)
        {
            // 오류 메시지 출력 후, 리스닝 소켓 닫고 서버 종료
            printf("Server : accept failed %d\n", getpid());
            close(socket_fd);
            return 0;
        }

        char ip[INET_ADDRSTRLEN]; // 클라이언트 IP주소를 저장할 문자열 버퍼
        // 클라이언트 주소 구조체에 IP주소를 문자열로 변환해서 ip에 저장
        inet_ntop(AF_INET, &client_addr.sin_addr, ip, sizeof(ip)); 
        // 자식 프로세스 생성
        pid = fork();
        // 포크 실패 처리
        if (pid == -1)
        {
            close(client_fd);
            close(socket_fd);
            exit(1); 
        }
        else if (pid == 0)
        {
            close(socket_fd); // 자식은 리스닝 소켓이 필요 없음
            time_t start = time(NULL);          // 자식 프로세스 시작 시간
            time_t end;                         // 자식 프로세스 종료 시간
            int hit = 0;
            int miss = 0;
            int len_out;                        // read() 반환값
            char input_url[BUFFSIZE];           // 처리할 URL 저장
            char hashed_url[41];                // SHA1 해시 결과 저장
            char temp_addr[512];                // 캐시 디렉토리 경로 저장
            char log_str[2048];                  // 로그 파일에 쓸 문자열 버퍼 (크기 증가)
            char result_msg[10];                // 클라이언트에게 보낼 결과 메시지 (HIT/MISS)
            int child_pid = getpid();           // 로깅을 위해 자식 PID 가져오기

            // 클라이언트 정보 가져오기
            char client_ip_str[INET_ADDRSTRLEN];
            // client_addr는 accept에서 채워짐 (부모로부터 복사)
            inet_ntop(AF_INET, &client_addr.sin_addr, client_ip_str, INET_ADDRSTRLEN);
            int client_port = ntohs(client_addr.sin_port);

            // 로그 파일 열기
            // log_addr 변수는 부모에서 설정되어 넘어옴 (~/logfile/logfile.txt)
            int log_fd = open(log_addr, O_CREAT | O_WRONLY | O_APPEND, 0777); // RDWR 대신 WRONLY 사용 가능
            if (log_fd == -1)
            {
                perror("Child: Log file open failed");
                exit(1); // 로그 파일 열기 실패 시 자식 종료
            }

            // 요청 처리 루프
            while (1)
            {
                char response_header[BUFFSIZE] = { 0, }; // HTTP 응답 헤더를 위한 버퍼
                char response_message[BUFFSIZE] = { 0, };// HTTP 응답 본문(메시지)을 위한 버퍼

                char tmp[BUFFSIZE] = { 0, };         // 파싱을 위해 요청 복사본을 저장할 임시 버퍼
                char method[20] = { 0, };            // HTTP 메소드(예: "GET")를 저장할 버퍼
                char input_url[BUFFSIZE] = { 0, };         // 요청된 URL을 저장할 버퍼

                char* tok = NULL;                   // strtok 함수를 위한 포인터
                
                ssize_t nread = read(client_fd, buf, BUFFSIZE - 1);
                
                // 읽을 게 없으면 break * 어차피, 계속해서 TCP 새로 만들어서 연결되기 때문에 빠르게 프로세스 정리 필요
                // Child process는 Web browser 의 요청에 응답 후 종료
                if (nread == 0) 
                {                    
                    break;                            
                }
                if (nread < 0)      //진짜 read 오류
                {                      
                    if (errno == EINTR) continue;     //시그널 인터럽트면 재시도
                    perror("read");                   ///그 외 오류 perror 
                    break;
                }


                buf[nread] = '\0';
                // tmp로 카피
                strncpy(tmp, buf, BUFFSIZE - 1);
                tmp[BUFFSIZE - 1] = '\0';          // ensure terminated

                // 수신된 요청 출력
                printf("[%s : %d] client was connected\n", ip, ntohs(client_addr.sin_port));
                puts("===============================");
                printf("Request from [%s : %d]\n", ip, ntohs(client_addr.sin_port));
                puts(buf);
                puts("===============================");

                // HTTP 요청 파싱
                tok = strtok(tmp, " "); // 첫 번째 토큰(HTTP 메소드) 가져오기
                if (tok != NULL) {
                    strncpy(method, tok, sizeof(method) - 1); // 메소드 복사
                    method[sizeof(method) - 1] = '\0';
                }


                if (strcmp(method, "GET") == 0) // 메소드가 GET인지 확인
                {
                    tok = strtok(NULL, " "); // 두 번째 토큰(URL) 가져오기
                    if (tok != NULL) {
                        strncpy(input_url, tok, sizeof(input_url) - 1); // URL 복사
                        input_url[sizeof(input_url) - 1] = '\0';
                    }
                }

                tok = strtok(input_url, "/");
                tok = strtok(NULL, "/");
                strncpy(input_url, tok, sizeof(input_url) - 1);
                input_url[sizeof(input_url) - 1] = '\0';
                printf("\n\n%s\n\n", input_url);

                // input_url이 없는경우, GET이 아닌 경우 무시
                if (strlen(input_url) > 0 && strcmp(method, "GET") == 0)
                {
                    // 캐싱 및 로깅 로직 시작
                    time_t current_time_t = time(NULL); // 현재 시간
                    struct tm* current_tm = localtime(&current_time_t);

                    sha1_hash(input_url, hashed_url); // URL -> SHA1 해시

                    char temp_front[4];  // 앞 3글자
                    char temp_back[38]; // 뒤 37글자

                    strncpy(temp_front, hashed_url, 3);
                    temp_front[3] = '\0';
                    strncpy(temp_back, hashed_url + 3, 37);
                    temp_back[37] = '\0';

                    // 캐시 디렉토리 경로 생성: home/cache/temp_front
                    // home 변수는 부모에서 설정되어 넘어옴 (~/cache)
                    snprintf(temp_addr, sizeof(temp_addr), "%s/%s", home, temp_front);

                    // 캐시 파일 전체 경로 생성: home/cache/temp_front/temp_back
                    char full_path[1024];
                    snprintf(full_path, sizeof(full_path), "%s/%s", temp_addr, temp_back);

                    // 캐시 디렉토리 생성 (없으면)
                    if (mkdir(temp_addr, 0777) == -1 && errno != EEXIST)
                    {
                        perror("Child: mkdir cache directory failed");
                        // 오류 발생 시 MISS로 처리하고 클라이언트에게 알림
                        miss++;
                        sprintf(result_msg, "MISS");
                        // 로그 기록 (MISS)
                        sprintf(log_str, "[MISS] ServerPID : %d | %s-[%d/%02d/%02d, %02d:%02d:%02d]\n",
                            child_pid, input_url,
                            current_tm->tm_year + 1900, current_tm->tm_mon + 1, current_tm->tm_mday,
                            current_tm->tm_hour, current_tm->tm_min, current_tm->tm_sec);
                        write(log_fd, log_str, strlen(log_str));
                        // 클라이언트에게 결과 전송
                        //write(client_fd, result_msg, strlen(result_msg));
                        //continue; 
                        // 해당 경우, 웹에 MISS만 전송되게 됨으로 삭제
                    }

                    // 캐시 파일 존재 여부 확인 (HIT/MISS)
                    int isHit = 0;
                    DIR* dir = opendir(temp_addr);
                    if (dir == NULL)
                    {
                        perror("Child: opendir cache directory failed");
                        // 오류 발생 시 MISS로 처리
                        miss++;
                        sprintf(result_msg, "MISS");
                        sprintf(log_str, "[MISS] ServerPID : %d | %s-[%d/%02d/%02d, %02d:%02d:%02d]\n",
                            child_pid, input_url,
                            current_tm->tm_year + 1900, current_tm->tm_mon + 1, current_tm->tm_mday,
                            current_tm->tm_hour, current_tm->tm_min, current_tm->tm_sec);
                        //write(log_fd, log_str, strlen(log_str));
                        //write(client_fd, result_msg, strlen(result_msg));
                        //continue; 
                        //해당 경우, 웹에 MISS만 전송되게 됨으로 삭제
                    }

                    struct dirent* entry;
                    while ((entry = readdir(dir)) != NULL)
                    {
                        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
                            continue;
                        if (strcmp(entry->d_name, temp_back) == 0) {
                            isHit = 1;
                            break;
                        }
                    }
                    closedir(dir);

                    // HIT/MISS 처리 및 로깅, 클라이언트 응답
                    if (isHit)
                    {
                        hit++;
                        sprintf(result_msg, "HIT");

                        // 로그 기록: [HIT] ServerPID : pid | 디렉토리/파일-[날짜]
                        sprintf(log_str, "[HIT] ServerPID : %d | %s/%s-[%d/%02d/%02d, %02d:%02d:%02d]\n",
                            child_pid, temp_front, temp_back,
                            current_tm->tm_year + 1900, current_tm->tm_mon + 1, current_tm->tm_mday,
                            current_tm->tm_hour, current_tm->tm_min, current_tm->tm_sec);
                        write(log_fd, log_str, strlen(log_str));

                        // 로그 기록: [HIT]URL 
                        sprintf(log_str, "[HIT]%s\n", input_url);
                        write(log_fd, log_str, strlen(log_str));

                        // HTTP 응답 메시지 본문 구성
                        int n = snprintf(response_message, sizeof(response_message),
                            "<h1>HIT</h1><br>" "%s:%d<br>""%s<br>""kw2019323043",
                            ip, ntohs(client_addr.sin_port), input_url);

                        if (n < 0 || n >= (int)sizeof(response_message)) // snprintf 오류 또는 잘림 확인
                        {
                            printf("response_message에 대한 snprintf 실패 또는 잘림 발생!\n");
                            // 오류 처리, 아마도 일반적인 오류 응답 전송
                        }

                        // HIT 시 파일 열 필요는 없으나, 캐시 내용을 읽어 보내야 한다면 여기서 open/read 필요
                        // 현재 요구사항에는 없으므로 생략.
                    }
                    else // MISS
                    {
                        int web_server_fd;
                        struct sockaddr_in web_server_addr;
                        int web_server_port = 80;

                        // 소켓 생성
                        if ((web_server_fd = socket(PF_INET, SOCK_STREAM, 0)) < 0)
                        {
                            // 실패 시 오류 메시지 출력 후 종료
                            printf("Can't open stream socket\n");
                            close(client_fd);
                            exit (1);
                        }

                        struct hostent* web_server_hostent;
                        web_server_hostent = gethostbyname(input_url)

                        if (web_server_hostent == NULL) 
                        {
                            // gethostbyname 실패 처리
                            herror("gethostbyname error\n"); //h_errono 값 기반으로 메시지 출력
                            close(web_server_fd);
                            close(client_fd);
                            exit(1);
                        }
                        // web_sever_addr 구조체 초기화 및 설정
                        bzero((char*)&web_server_addr, sizeof(web_server_addr));      // 구조체 0으로 초기화
                        web_server_addr.sin_family = AF_INET;                     // IPv4
                        web_server_addr.sin_addr = *((struct in_addr*)web_server_hostent->h_addr_list[0]);
                        web_server_addr.sin_port = htons(web_server_port);                 // 호스트 바이트 순서를 네트워크 바이트 

                        if (connect(web_server_fd, (struct sockaddr*)&web_server_addr, sizeof(web_server_addr)) < 0)
                        {
                            perror("Connect to web server failed\n");
                            close(web_server_fd);
                            close(client_fd);
                            exit(1);
                        }

                        write(web_server_fd, buf, nread);
                        
                        char buf_web_server[BUFFSIZE];
                        ssize_t n_read_web_server;

                        int cache_fd = open(full_path, O_CREAT | O_WRONLY | O_TRUNC, 0777);

                        while ((n_read_web_server = read(web_server_fd, buf_web_server, BUFFSIZE)) > 0)
                        {
                            alarm(0);

                            // MISS면, 캐시 파일 생성 (내용 없이 생성만)
                            if (cache_fd == -1)
                            {
                                perror("Cache file creation failed (MISS)");
                                // 파일 생성 실패해도 MISS로 처리하고 로깅은 진행
                            }
                            else
                            {
                                write(cache_fd, buf_web_server, n_read_web_server);
                            }

                            write(client_fd, buf_web_server, n_read_web_server);

                        }

                        miss++;
                        sprintf(result_msg, "MISS");

                        // 로그 기록: [MISS] ServerPID : pid | URL-[날짜]
                        sprintf(log_str, "[MISS] ServerPID : %d | %s-[%d/%02d/%02d, %02d:%02d:%02d]\n",
                            child_pid, input_url,
                            current_tm->tm_year + 1900, current_tm->tm_mon + 1, current_tm->tm_mday,
                            current_tm->tm_hour, current_tm->tm_min, current_tm->tm_sec);
                        write(log_fd, log_str, strlen(log_str));

                        close(cache_fd); // 생성 후 바로 닫기
                        close(web_server_fd);
                    }

                    // HTTP 응답 헤더 구성
                    int n = snprintf(response_header, sizeof(response_header),
                        "HTTP/1.0 200 OK\r\n"                // 상태 라인
                        "Server: 2018 simple web server\r\n" // 서버 헤더
                        "Content-Length: %lu\r\n"            // Content-Length 헤더 (response_message의 길이)
                        "Content-Type: text/html; charset=utf-8\r\n" // Content-Type 헤더 (한글 포함 시 charset 명시)
                        "\r\n",                              // 헤더 끝 (빈 줄)
                        strlen(response_message));
                    if (n < 0 || n >= (int)sizeof(response_header)) // snprintf 오류 또는 잘림 확인
                    {
                        printf("response_header에 대한 snprintf 실패 또는 잘림 발생!\n");
                        // 오류 처리
                    }

                    // 클라이언트에게 HTTP 응답 헤더 전송
                    write(client_fd, response_header, strlen(response_header));
                    // 클라이언트에게 HTTP 응답 메시지 본문 전송
                    write(client_fd, response_message, strlen(response_message));

                    // 클라이언트 연결 종료 정보 출력
                    printf("[%s : %d] client was disconnected.\n", ip, ntohs(client_addr.sin_port));

                }
            }

            // 루프 종료 후 처리 

            end = time(NULL); // 자식 프로세스 종료 시간 측정
            time_t diff = end - start; // 실행 시간 계산

            // 실행 시간(diff) -> 일, 시, 분, 초 단위로 변환
            int sec = diff % 60; diff /= 60;
            int min = diff % 60; diff /= 60;
            int hour = diff % 24; diff /= 24;
            int day = (int)diff; // 남은 diff는 일

            // 종료 로그 메시지 생성 
            char terminated_str[256];
            if (day > 0) {
                sprintf(terminated_str, "[Terminated] ServerPID : %d | run time: %d day %d hour %d min %d sec. #request hit: %d, miss: %d\n", child_pid, day, hour, min, sec, hit, miss);
            }
            else if (hour > 0) {
                sprintf(terminated_str, "[Terminated] ServerPID : %d | run time: %d hour %d min %d sec. #request hit: %d, miss: %d\n", child_pid, hour, min, sec, hit, miss);
            }
            else if (min > 0) {
                sprintf(terminated_str, "[Terminated] ServerPID : %d | run time: %d min %d sec. #request hit: %d, miss: %d\n", child_pid, min, sec, hit, miss);
            }
            else {
                sprintf(terminated_str, "[Terminated] ServerPID : %d | run time: %d sec. #request hit: %d, miss: %d\n", child_pid, sec, hit, miss);
            }

            // 종료 로그를 파일에 기록
            write(log_fd, terminated_str, strlen(terminated_str));

            // 로그 파일 디스크립터 닫기
            close(log_fd);

            // 클라이언트 연결 종료 메시지 출력

            // 클라이언트 소켓 닫기
            close(client_fd);

            // 자식 프로세스 정상 종료
            exit(0);

        }
        else
        {

        }
        close(client_fd); // 클라이언트 소켓 닫기
    }
    close(socket_fd); // 소켓 닫기

    return 0;
}
