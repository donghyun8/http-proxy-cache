/////////////////////////////////////////////////////////////////////////
// File Name   : proxy_cache.c                                         //
// Date        : 2025/06/5                                            //
// OS          : Ubuntu 20.04.6 Desktop 64bits                         //
// Author      : Shin Dong Hyun                                        //
// Student ID  : 2019323043                                            //
// ------------------------------------------------------------------- //
// Title       : System Programming Assignment #3-2   (proxy server)   //
// Description :                                                       //
//      - 웹 브라우저의 HTTP GET 요청을 수신하여 캐싱하는 프로그램     //
//      - 웹 브라우저로부터 연결 요청을 수락하면 자식 프로세스 생성    //
//      - 자식 프로세스 동작                                           //
//        * HTTP GET 요청 메시지 수신                                  //
//        * 요청 메시지에서 URL 추출 후, SHA1 해시 생성                //
//        * 생성된 해시값 기반 캐싱 여부 확인(HIT/MISS 판별)           //
//        * MISS라면 해당 url 웹서버에 request를 보내고 받은 response  //
//          를 그대로 웹 브라우저에 중계하고 캐시파일에 기록한다.      //
//        * 웹 서버에 요청을 보내고 25초가 지나면 SIGALRM 시그널에     //
//          에 대한 핸들러 함수를 통해 "응답 없음" 출력 후             //
//          자식 프로세스 종료                                         //
//        * HIT이라면 MISS에서 기록한 cache파일을 그대로 브라우저에    //
//          전송한다.                                                  //
//        * HIT/MISS 결과에 따라서 로그 기록하는데 사용자가 요청한     //
//          URL에 대해서만 로깅하도록 로직 구현                        //
//        * 로그 기록 시, 세마포어를 통해 크리티컬 섹션을 지정해       //
//          한번에 한 프로세스만 기록할 수 있도록 구현                 //
//          *** 이 때, 스레드를 생성하여 스레드에게 작업을 위임 ***    //
//      - 부모 프로세스는 SIGCHLD 시그널 핸들러로 좀비 프로세스 방지   //
//      - 부모 프로세스는 SIGINT 시그널 핸들러로 ctrl + c 강제종료 시  //
//        로그 기록 및 자원 정리 후 종료 처리                          //
//        * 이를 위해 몇개 변수를 전역변수로 관리(log_fd 등..)         // 
//      - 자식 프로세스는 SIGINT 시그널 핸들러를 SIG_DFL로             //
//        디폴트 동작으로 무시                                         //
///////////////////////////////////////////////////////////////////////// 

#include <sys/sem.h>      // semaphore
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
#include <pthread.h>      // pthread_function()

#define BUFFSIZE 1024
#define PORTNO   39999

int sub_process_count = 0;  // 서브 프로세스 카운트 전역변수로 0으로 초기화 
time_t server_start_time;   // 메인 프로세스 시작 시간 전역변수로 관리
int log_fd;                 // 로그 파일 디스크립터 전역변수로 관리 - SIGINT에서 제어하기 위함
int socket_fd;               // 서버 소켓 fd(리스닝) 전역변수로 관리 - SIGINT에서 제어하기 위함
int semid;                  // 세마포어 id

/////////////////////////////////////////////////////////////////////////
// p                                                                   //
// =================================================================== //
// Input :  int semid (세마포어 id)                                    //
// Output:  없음                                                       //
// Purpose: 매개변수로 받은 semid에 대하여, sembuf 구조체를 초기화하고 //
//          semop를 통해 세마포어 값을 1 감소시키는 p연산 수행         //
//          만약 세마포어 값이 0이면, 0보다 커질 때까지 block          //
//          SEM_UNDO 플래그 사용 -> 비정상 종료 시 세마포어 값 자동복구//
//          연산 실패 시 오류 메시지 출력 -> 프로그램 종료             //
/////////////////////////////////////////////////////////////////////////
void p(int semid)
{
    struct sembuf pbuf;
    pbuf.sem_num = 0;
    pbuf.sem_op = -1; // 세마포어 값 -1 감소
    pbuf.sem_flg = SEM_UNDO; // 프로세스 종료 시 자동 복구 

    // pbuf 연산을 수행
    if ((semop(semid, &pbuf, 1)) == -1)
    {
        perror("p : semop failed");
        exit(1);
    }
}

/////////////////////////////////////////////////////////////////////////
// v                                                                   //
// =================================================================== //
// Input :  int semid (세마포어 id)                                    //
// Output:  없음                                                       //
// Purpose: 매개변수로 받은 semid에 대하여, sembuf 구조체를 초기화하고 //
//          semop를 통해 세마포어 값을 1 증가시키는 v연산 수행         //
//          해당 semid 세마포어에 대기 중인 프로세스가 있다면 깨운다   //
//          SEM_UNDO 플래그 사용 -> 비정상 종료 시 세마포어 값 자동복구//
//          연산 실패 시 오류 메시지 출력 -> 프로그램 종료             //
/////////////////////////////////////////////////////////////////////////
void v(int semid)
{
    struct sembuf vbuf;
    vbuf.sem_num = 0; 
    vbuf.sem_op = 1; // 세마포어 값을 1 증가
    vbuf.sem_flg = SEM_UNDO; // 프로세스 종료 시 자동 복구 

    // vbuf 연산을 수행
    if ((semop(semid, &vbuf, 1)) == -1)
    {
        perror("v : semop failed");
        exit(1);
    }
}

/////////////////////////////////////////////////////////////////////////
// thread_log                                                          //
// =================================================================== //
// Input :  void* log_str (기록할 로그 메시지 문자열을 가리키는 포인터)//
// Output:  void* (항상 NULL을 반환하며, 실제 의미는 없음)             //
// Purpose: 전달받은 로그 메시지를 파일에 기록하는 작업을 수행하는     //
//          스레드 함수. 로그 기록 전후로 세마포어를 사용하여          //
//          critical section에 대한 동시 접근을 제어한다.              //
//          - 세마포어 p 연산 전 "waiting for semaphore" 메시지 출력   //
//          - p 연산 성공 후 "in the critical zone" 메시지 출력        //
//          - 로그 파일에 log_str 내용 기록 (write)                    //
//          - 세마포어 v 연산 전 "exited the critical zone" 메시지 출력//
//          - 스레드 종료 전, 자신의 TID와 함께 "TID# ... is exited"   //
//            메시지 출력                                              //
//          - 작업 완료 후 pthread_exit(NULL)을 호출하여 스레드 종료.  //
/////////////////////////////////////////////////////////////////////////
void* thread_log(void* log_str)
{
    printf("*PID# %d is waiting for the semaphore.\n", getpid()); // p 전 프로세스 세마포어 대기 출력
    p(semid); // 세마포어 감소, 0이면 block 
    printf("*PID# %d is in the critical zone.\n", getpid()); // 이 부분에 들어왔다는건 critical section에 진입했다는 의미, 출력
    write(log_fd, (char*)log_str, strlen((char*)log_str)); //로그 기록
    //sleep(10); 
    printf("*PID# %d is exited the critical zone.\n", getpid()); // v로 세마포어 반납 전 반납을 알리는 출력
    v(semid);
    printf("* TID# %lu is exited.\n", (unsigned long)pthread_self());
    pthread_exit(NULL);
}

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


/////////////////////////////////////////////////////////////////////////
// time_handler                                                        //
// =================================================================== //
// Input :  int signo                                                  //
// Output:  void(없음)                                                 //
// Purpose: SIGALRM 시그널을 처리,                                     //
//          SIGALRM 시그널을 받으면, 이 함수가 호출되어                //
//          "==========응답 없음==========\n" 출력 후                  //
//          자식 프로세스 종료                                         //         
/////////////////////////////////////////////////////////////////////////
static void time_handler(int signo)
{
    printf("==========응답 없음==========\n");
    exit(1); // 자식프로세스 종료
}


/////////////////////////////////////////////////////////////////////////
// sigint_handler                                                      //
// =================================================================== //
// Input :  int signo                                                  //
// Output:  void(없음)                                                 //
// Purpose: SIGINT 시그널을 처리,                                      //
//          SIGINT 시그널을 받으면, 이 함수가 호출되어                 //
//          서버 run time 계산 후, 종료 로그를 구성해 기록             //
//          fd 자원 정리 후, exit(0)로 종료                            //         
/////////////////////////////////////////////////////////////////////////
void sigint_handler(int signo)
{
    time_t server_end_time = time(NULL);
    time_t diff = server_end_time - server_start_time; // 실행 시간 계산

    // 실행 시간(diff) -> 일, 시, 분, 초 단위로 변환
    int sec = diff % 60; diff /= 60;
    int min = diff % 60; diff /= 60;
    int hour = diff % 24; diff /= 24;
    int day = (int)diff; // 남은 diff는 일

    // 종료 로그 메시지 생성 
    char terminated_str[256];
    if (day > 0) {
        sprintf(terminated_str, "**SERVER** [Terminated] run time: %d day %d hour %d min %d sec. #sub process: %d\n", day, hour, min, sec, sub_process_count);
    }
    else if (hour > 0) {
        sprintf(terminated_str, "**SERVER** [Terminated] run time: %d hour %d min %d sec. #sub process: %d\n", hour, min, sec, sub_process_count);
    }
    else if (min > 0) {
        sprintf(terminated_str, "**SERVER** [Terminated] run time: %d min %d sec. #sub process: %d\n", min, sec, sub_process_count);
    }
    else {
        sprintf(terminated_str, "**SERVER** [Terminated] run time: %d sec. #sub process: %d\n", sec, sub_process_count);
    }

    // 종료 로그를 파일에 기록
    write(log_fd, terminated_str, strlen(terminated_str));

    // 세마포어 제거
    if (semctl(semid, 0, IPC_RMID, NULL) == -1) 
    {
        perror("sigint_handler: semctl IPC_RMID failed");
    }

    // 로그 파일 디스크립터 닫기
    close(log_fd);

    close(socket_fd); // 소켓 닫기

    //  종료
    exit(0);
    
}

/////////////////////////////////////////////////////////////////////////
// strcasestr                                                          //
// =================================================================== //
// Input :  const char *haystack, const char *needle                   //
//          needle은 찾고자 하는 문자열이고,                           // 
//          haystack은 needle을 찾는 대상이 되는 문자열                //
// Output:  char* -> needle이 없으면 NULL, 있으면 위치 반환            //
// Purpose: 사용자가 요청한 URL만 로깅하도록 하는 로직에 사용,         //
//          strstr과 같은 동작(haystack에서 needle을 찾는 동작)        //
//          단, strstr과 달리 대소문자 비교X                           //         
/////////////////////////////////////////////////////////////////////////
char *strcasestr(const char *haystack, const char *needle)
{
    int size = strlen(needle); 

    //strnacsecmp를 통해 needle을 계속해서 비교
    while(*haystack) {
        if(strncasecmp(haystack, needle, size) == 0) {
            return (char *)haystack;
        }
        haystack++;
    }

    return NULL; // 못 찾으면 NULL 반환
}

/////////////////////////////////////////////////////////////////////////
// main                                                                //
// =================================================================== //
// Input :  없음                                                       //
// Output: int -> 프로그램 종료 시 0 반환 (정상 종료 시)               //
// Purpose: - 서버 시작 시간 저장, SIGINT 핸들러 등록                  // 
//          - 세마포어 초기화 작업(semget, setctl)                     // 
//          - 소켓 생성, 바인딩, 리스닝,등 서버 초기 설정 수행         //
//          - 홈 디렉토리 하위에 캐시(~/cache) 및 로그(~/logfile)      //
//            디렉토리 생성                                            //
//          - SIGCHLD 시그널 핸들러(handler) 등록                      //
//          - 무한 루프 내에서 클라이언트 연결 요청을 accept           //
//          - 연결 수락 시 fork()를 통해 자식 프로세스 생성            //
//          - 부모 프로세스는 다음 연결 요청을 계속 대기               //
//          - 자식 프로세스:                                           //
//              * 리스닝 소켓(socket_fd) 닫고 클라이언트와 통신 시작   //
//              * SIGALRM 핸들러 등록                                  //
//              * 클라이언트로부터 HTTP GET 요청 read                  //
//              * 읽은 내용에서 URL을 추출                             //
//              * URL을 SHA1 해시하여 캐시 경로 생성                   //
//              * opendir/readdir로 캐시 파일 존재 여부(HIT/MISS) 확인 //
//              * MISS라면 해당 url 웹서버에 request를 보내고          //
//                받은 response를 그대로 웹 브라우저에 중계하고        //
//                캐시파일에 기록한다.                                 //
//              * 웹 서버에 요청을 보내고 10초가 지나면                //
//                SIGALRM 시그널에에 대한 핸들러 함수를 통해           //
//                "응답 없음" 출력 후 자식 프로세스 종료               //
//              * HIT이라면 MISS에서 기록한 cache파일을 브라우저에     //
//                전송한다.                                            //
//              * HIT/MISS에 따른 로그 기록을 사용자가 요청한 url만    //
//                로깅하고, exit(0)으로 자식프로세스 종료              //
//              * 로그 기록 시, 세마포어를 통해 크리티컬 섹션을 지정   //
//                한번에 한 프로세스만 기록할 수 있도록 구현           // 
//             *** 이 때, 스레드를 생성하여 스레드에게 작업을 위임 *** // 
//          - 종료된 자식 프로세스는 SIGCHLD 핸들러에서 waitpid로 정리 //
//          - SIGINT시, sigint_handler() 호출                          // 
/////////////////////////////////////////////////////////////////////////

int main()
{
    server_start_time = time(NULL);     // 메인 프로세스 시작시간 저장
    signal(SIGINT, sigint_handler);     // SIGINT 핸들러 등록

    // semctl() 인자로 사용될 공용체 [ 명령 flag(SETVAL, GETVAL ...)에 따라 다른 타입의 값을 전달하기 위해 사용]
    union semun
    {
        int val;  // SETVAL 명령 시 사용되며, 세마포어 초기값을 val로 초기화
        struct semid_ds* buf;  // 세마포어 상태 정보
        unsigned short int* array; // 모든 세마포어 값
    } arg;


    // 세마포어 생성 or 가져오기
    // 과제요구사항에 맞게 포트번호로 semkey 생성
    // 세마포어 세트 1개 생성, IPC_CREAT -> 해당 키의 세마포어가 없으면 새로 생성
    if ((semid = semget((key_t)PORTNO, 1, IPC_CREAT | 0666)) == -1)
    {
        // semget 실패 시 오류 메시지 출력 후 종료
        perror("semget failed");
        exit(1);
    }

    arg.val = 1; // 세마포어 초기값 1로 설정

    // semctl() 함수로 세마포어 값 설정
    if ((semctl(semid, 0, SETVAL, arg)) == -1)
    {
        // semctl() 실패 시 오류 메시지 출력 후 종료
        perror("semctl failed");
        exit(1);
    }

    struct sockaddr_in server_addr, client_addr; // 서버, 클라이언트의 주소 정보를 담는 구조체
    int client_fd;                    // 클라이언트 소켓 fd
    int len, len_out;                            // 주소 구조체 크기(len), 입출력 바이트 수(len_out)
    int state;                                   // 상태 체크 변수 
    char buf[BUFFSIZE];                          // 클라이언트로부터 수신한 데이터를 저장할 버퍼
    pid_t pid;                                   // fork() 반환값을 저장할 프로세스 ID

    time_t server_start = time(NULL);   // main process 시작 시간   
    time_t server_end;                  // main process 종료 시간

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

    // 로그 파일 열기
    // log_addr 변수는 부모에서 설정되어 넘어옴 (~/logfile/logfile.txt)
    log_fd = open(log_addr, O_CREAT | O_WRONLY | O_APPEND, 0777); // RDWR 대신 WRONLY 사용 가능
    if (log_fd == -1)
    {
        perror("Child: Log file open failed");
        exit(1); // 로그 파일 열기 실패 시 자식 종료
    }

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
            sub_process_count--;   // 포크 실패 시 서브프로세스 카운트 감소
            close(client_fd);
            close(socket_fd);
            exit(1); 
        }
        else if (pid == 0)
        {
            signal(SIGINT, SIG_DFL); // SIGINT 로그는 메인 프로세스에 한해서만 남아야 하기 때문에, fork된 시점에서는 default(무시)로 처리되도록 설정
            signal(SIGALRM, time_handler);      // SIGALRM에 대한 시그널 핸들러 함수 등록

            close(socket_fd); // 자식은 리스닝 소켓이 필요 없음
            time_t start = time(NULL);          // 자식 프로세스 시작 시간
            time_t end;                         // 자식 프로세스 종료 시간
            int hit = 0;                        // hit count
            int miss = 0;                       // miss count
            int len_out;                        // read() 반환값
            char input_url[BUFFSIZE];           // 캐싱 처리할 URL 저장
            char host_only_url[BUFFSIZE];       // 호스트 only 저장한 URL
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
                /*
                printf("[%s : %d] client was connected\n", ip, ntohs(client_addr.sin_port));
                puts("===============================");
                printf("Request from [%s : %d]\n", ip, ntohs(client_addr.sin_port));
                puts(buf);
                puts("===============================");
                */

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

                char tmp_input_url[BUFFSIZE]; // input_url strtok으로 자를 템프 문자열
                strcpy(tmp_input_url, input_url); // 먼저 복사하고


                //과제서 http만 다루기 때문에 http:// 7글자를 input_url에서 제거
                //앞 7글자가 http:// 인지 확인 후 제거
                if (strncmp(input_url, "http://", 7) == 0)
                {
                    memmove(input_url, input_url + 7, strlen(input_url + 7) + 1);
                }                

                //printf("\n\n%s\n\n", input_url);

                tok = strtok(tmp_input_url, "/");
                tok = strtok(NULL, "/");
                strncpy(host_only_url, tok, sizeof(host_only_url) - 1); // host only url에 저장
                host_only_url[sizeof(host_only_url) - 1] = '\0'; //host only url 마지막에 널 종료 추가 
                //printf("\n\n%s\n\n", host_only_url);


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
                        sprintf(log_str, "[MISS]%s-[%d/%02d/%02d, %02d:%02d:%02d]\n",
                            input_url,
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
                        sprintf(log_str, "[MISS]%s-[%d/%02d/%02d, %02d:%02d:%02d]\n",
                            input_url,
                            current_tm->tm_year + 1900, current_tm->tm_mon + 1, current_tm->tm_mday,
                            current_tm->tm_hour, current_tm->tm_min, current_tm->tm_sec);
                    }

                    struct dirent* entry;
                    while ((entry = readdir(dir)) != NULL)
                    {
                        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
                            continue;
                        if (strcmp(entry->d_name, temp_back) == 0) 
                        {
                            isHit = 1;
                            break;
                        }
                    }
                    closedir(dir);

                    // HIT/MISS 처리 및 로깅, 클라이언트 응답
                    if (isHit)
                    {
                        hit++;

                        // 캐시파일 fd 읽기 전용으로 열기
                        int cache_fd = open(full_path, O_RDONLY, 0777);
                        // 실패 시, 에러 출력 후, client_fd 닫고 강제 종료
                        if (cache_fd == -1)
                        {
                            perror("Cache file creation failed (HIT)");
                            close(client_fd);
                            exit(1);
                        }

                        ssize_t n_read_cache; // 캐시 파일 read 데이터 저장할 변수
                        char  buf_cache[BUFFSIZE]; // 캐시 파일 read 저장할 버퍼
                        char* log_flag; // 로깅 할 지 여부 저장 하는 플래그;
                        int logged = 0; // 로깅 중복 방지용 변수

                        // while문으로 끝날 때까지 읽기
                        while ((n_read_cache = read(cache_fd, buf_cache, BUFFSIZE)) > 0)
                        {
                            write(client_fd, buf_cache, n_read_cache); // 웹 브라우저에 읽은 내용 그대로 전송
                            // strcasestr이 NULL이 아니다 = 해당 문자열이 있다(대소문자 비교x) -> 일때만 로깅, logged == 0 일때만 로깅을 &&로 묶어서 중복 로깅 방지
                            if ((log_flag = strcasestr(buf_cache, "Content-Type: text/html")) != NULL && logged == 0)
                            {
                                logged++;
                                // 로그 기록: [HIT] 디렉토리/파일-[날짜]\n[HIT]URL 
                                sprintf(log_str, "[HIT]%s/%s-[%d/%02d/%02d, %02d:%02d:%02d]\n[HIT]%s\n",
                                    temp_front, temp_back,
                                    current_tm->tm_year + 1900, current_tm->tm_mon + 1, current_tm->tm_mday,
                                    current_tm->tm_hour, current_tm->tm_min, current_tm->tm_sec, input_url);

                                int err; // pthread_create() 반환값 에러 체킹용
                                pthread_t tid; //thread id 저장할 변수
                                err = pthread_create(&tid, NULL, thread_log, (void*)log_str); // 스레드 생성

                                // err == 0이면 정상, 이외는 에러
                                if (err != 0)
                                {
                                    // 에러 출력 후 종료
                                    printf("prhread_create() error.\n");
                                    exit(1);
                                }
                                else // 에러가 아니라면
                                {
                                    // 정상적으로 create 되었으므로 create 문구 출력
                                    printf("* PID# %d create the * TID# %lu\n", getpid(), (unsigned long)tid);

                                    // 메인 스레드가 종료될 때까지 기다리도록 join 
                                    void* thread_return_value;
                                    int join_err = pthread_join(tid, &thread_return_value);
                                    // 에러 출력 후 종료
                                    printf("prhread_join() error.\n");
                                    exit(1);
                                }
                            }
                        }
                        
                        // read 반환값이 -1, 즉 오류일 때 처리
                        if (n_read_cache < 0)
                        {
                            perror("read error");                   
                            close(cache_fd);
                            close(client_fd);
                            exit(1);
                        }

                        close(cache_fd); // 캐시 파일 디스크립터 닫기

                        // 클라이언트 소켓 닫기
                        close(client_fd);

                        // 클라이언트 연결 종료 정보 출력
                        //printf("[%s : %d] client was disconnected.\n", ip, ntohs(client_addr.sin_port));
                        // 자식 프로세스 정상 종료
                        exit(0);
                    }
                    else // MISS
                    {
                        int web_server_fd; // 웹 서버 소켓 fd 
                        struct sockaddr_in web_server_addr; // 웹 서버 addr
                        int web_server_port = 80; // 웹 서버 port(TCP, HTTP 기본 포트)

                        // 소켓 생성
                        if ((web_server_fd = socket(PF_INET, SOCK_STREAM, 0)) < 0)
                        {
                            // 실패 시 오류 메시지 출력 후 종료
                            printf("Can't open stream socket\n");
                            close(client_fd); 
                            exit (1);
                        }

                        // input_url (파싱된 호스트명)을 사용하여 웹 서버 IP 주소 정보 가져오기
                        struct hostent* web_server_hostent;
                        web_server_hostent = gethostbyname(host_only_url); // 호스트 이름으로 IP 주소 등 정보 구조체 

                        if (web_server_hostent == NULL) 
                        {
                            // gethostbyname 실패 처리
                            herror("gethostbyname error\n"); //h_errono 값 기반으로 메시지 출력
                            close(web_server_fd); // 웹 서버 소켓 닫기
                            close(client_fd); // 클라이언트 소켓 닫기
                            exit(1);
                        }
                        // web_sever_addr 구조체 초기화 및 설정
                        bzero((char*)&web_server_addr, sizeof(web_server_addr));      // 구조체 0으로 초기화
                        web_server_addr.sin_family = AF_INET;                     // IPv4
                        // gethostbyname으로 얻은 IP주소를 sockaddr_in에 복사
                        web_server_addr.sin_addr = *((struct in_addr*)web_server_hostent->h_addr_list[0]); 
                        web_server_addr.sin_port = htons(web_server_port);                 // 호스트 바이트 순서를 네트워크 바이트 

                        // 웹 서버에 connect
                        if (connect(web_server_fd, (struct sockaddr*)&web_server_addr, sizeof(web_server_addr)) < 0)
                        {
                            // connect 실패 시 오류 메시지 출력 후 자식 프로세스 종료
                            perror("Connect to web server failed\n");
                            close(web_server_fd); // 웹 서버 소켓 닫기
                            close(client_fd); // 클라이언트 소켓 닫기
                            exit(1); // 자식 프로세스 종료
                        }

                        write(web_server_fd, buf, nread); // nread는 clinet_fd로부터 읽은 요청의 길이
                        alarm(25); // 웹서버로 요청 보낸 후 응답을 기다리기 위해 넉넉하게 25초 타임아웃 설정
                        
                        char buf_web_server[BUFFSIZE]; // 웹 서버로부터 응답을 받을 버퍼
                        ssize_t n_read_web_server; // 웹 서버로부터 읽은 바이트 수

                        // full_path는 캐시 파일에 전체 경로
                        int cache_fd = open(full_path, O_CREAT | O_WRONLY | O_TRUNC, 0777);
                        if (cache_fd == -1)
                        {
                            // 캐시 파일 생성 실패 시 오류 메시지 출력 후 자식프로세스 종료
                            perror("Cache file creation failed (MISS)");
                            alarm(0); // 설정된 알람 해제 
                            close(web_server_fd);
                            close(client_fd);
                            exit(1);
                        }

                        char* log_flag; // 로깅 할 지 여부 저장 하는 플래그;
                        int logged = 0; // 로깅 중복 방지용 변수
                        // 웹 서버로부터 응답 데이터를 읽어와 처리 루프
                        // 성공적으로 데이터를 읽어 왔다면
                        while ((n_read_web_server = read(web_server_fd, buf_web_server, BUFFSIZE)) > 0)
                        {
                            // printf("\n\n %ld \n\n", n_read_web_server);
                            write(cache_fd, buf_web_server, n_read_web_server); // 읽어온 데이터를 캐시 파일에 저장
                            write(client_fd, buf_web_server, n_read_web_server); // 읽어온 데이터를 클라이언트에게 전송
                            // strcasestr이 NULL이 아니다 = 해당 문자열이 있다(대소문자 비교x) -> 일때만 로깅, logged == 0 일때만 로깅을 &&로 묶어서 중복 로깅 방지
                            if ((log_flag = strcasestr(buf_web_server, "Content-Type: text/html")) != NULL && logged == 0)
                            {
                                logged++;
                                
                                // 로그 기록: [MISS]URL-[날짜]
                                sprintf(log_str, "[MISS]%s-[%d/%02d/%02d, %02d:%02d:%02d]\n",
                                    input_url,
                                    current_tm->tm_year + 1900, current_tm->tm_mon + 1, current_tm->tm_mday,
                                    current_tm->tm_hour, current_tm->tm_min, current_tm->tm_sec);
                                
                                int err; // pthread_create() 반환값 에러 체킹용
                                pthread_t tid; //thread id 저장할 변수
                                err = pthread_create(&tid, NULL, thread_log, (void*)log_str); // 스레드 생성

                                // err == 0이면 정상, 이외는 에러
                                if (err != 0)
                                {
                                    // 에러 출력 후 종료
                                    printf("prhread_create() error.\n");
                                    exit(1);
                                }
                                else // 에러가 아니라면
                                {
                                    // 정상적으로 create 되었으므로 create 문구 출력
                                    printf("* PID# %d create the * TID# %lu\n", getpid(), (unsigned long)tid);
                                    
                                    // 메인 스레드가 종료될 때까지 기다리도록 join 
                                    void* thread_return_value;
                                    int join_err = pthread_join(tid, &thread_return_value);
                                    // 에러 출력 후 종료
                                    printf("prhread_join() error.\n");
                                    exit(1);
                                }
                            }
                        }
                        alarm(0); // 웹 서버 응답이 모두 끝나면 알람 해제

                        // read 작업이 -1, 오류라면
                        if (n_read_web_server < 0)
                        {
                            int remove_err_check;
                            // 생성된 캐시파일은 비정상적인 캐시파일이므로 삭제
                            if ((remove_err_check = remove(full_path)) == -1)
                            {
                                printf("remove 실패, 캐시 파일 수동 삭제 요망\n");
                            }
                            
                            perror("read");                   // 그 외 오류 perror 
                            close(cache_fd);
                            close(web_server_fd);
                            close(client_fd);
                            exit(1);
                        }

                        miss++;
                        

                        close(cache_fd); // 생성 후 바로 닫기
                        close(web_server_fd);

                        // 클라이언트 소켓 닫기
                        close(client_fd);

                        // 클라이언트 연결 종료 정보 출력
                        //printf("[%s : %d] client was disconnected.\n", ip, ntohs(client_addr.sin_port));
                        // 자식 프로세스 정상 종료
                        exit(0);
                    }
                }
            }
            // read 오류 후 while문 break시 fd 정리 및 종료
            close(client_fd); 
            exit(0);
        }
        else
        {
            sub_process_count++;                // 서브프로세스 카운트 증가
        }
        close(client_fd);
    }
    close(socket_fd); // 소켓 닫기

    return 0;
}
