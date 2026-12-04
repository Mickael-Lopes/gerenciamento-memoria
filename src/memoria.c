#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PASTA "resultados"
#define ARQ_MEMORIA PASTA "/memoria.csv"
#define ARQ_RESUMO PASTA "/resumo.csv"
#define MAX_REGISTROS 7

typedef struct {
    long vmsize;
    long rss;
    long pss;
    long private_dirty;
    long shared_dirty;
} medida;

typedef struct {
    const char *etapa;
    const char *processo;
    pid_t pid;
    medida valores;
} registro;

typedef struct {
    registro itens[MAX_REGISTROS];
    int total;
} historico;

typedef struct {
    long conta_um;
    long conta_dois;
} contagem;

typedef struct {
    contagem paginas;
    long faltas;
    double tempo_ms;
} retorno;

typedef struct {
    contagem pai;
    retorno filho;
} resultado;

typedef struct {
    const char *entrada;
    const char *cenario;
    const char *modo;
    int compartilhada;
    long repeticao;
    long memoria_mib;
    long percentual;
    long pagina;
    long total_paginas;
    long modificar;
    size_t tamanho;
} execucao;

static int falha(const char *motivo)
{
    fprintf(stderr, "erro: %s\n", motivo);
    return -1;
}

static int falha_sistema(const char *chamada)
{
    fprintf(stderr, "erro: %s: %s\n", chamada, strerror(errno));
    return -1;
}

static void uso(const char *programa)
{
    fprintf(stderr, "uso: %s entrada.csv --cenario X --modo private|shared [--repeticao N]\n", programa);
}

static int ler_argumentos(int argc, char **argv, execucao *ex)
{
    memset(ex, 0, sizeof *ex);
    ex->repeticao = 1;
    if (argc < 2)
        return -1;
    ex->entrada = argv[1];
    for (int i = 2; i < argc; i++) {
        if (i + 1 >= argc)
            return -1;
        if (strcmp(argv[i], "--cenario") == 0)
            ex->cenario = argv[++i];
        else if (strcmp(argv[i], "--modo") == 0)
            ex->modo = argv[++i];
        else if (strcmp(argv[i], "--repeticao") == 0)
            ex->repeticao = strtol(argv[++i], NULL, 10);
        else
            return -1;
    }
    if (!ex->cenario || !ex->modo || ex->repeticao < 1)
        return -1;
    if (strcmp(ex->modo, "shared") == 0)
        ex->compartilhada = 1;
    else if (strcmp(ex->modo, "private") != 0)
        return -1;
    return 0;
}

static int ler_cenario(execucao *ex)
{
    FILE *f = fopen(ex->entrada, "r");
    char linha[256];
    char nome[64];
    long memoria;
    long percentual;
    int achou = 0;

    if (!f)
        return falha("não foi possível abrir o arquivo de entrada");
    while (!achou && fgets(linha, sizeof linha, f)) {
        if (sscanf(linha, " %63[^,],%ld,%ld", nome, &memoria, &percentual) != 3)
            continue;
        if (strcmp(nome, ex->cenario) == 0) {
            ex->memoria_mib = memoria;
            ex->percentual = percentual;
            achou = 1;
        }
    }
    fclose(f);
    if (!achou)
        return falha("cenário não encontrado na entrada");
    if (ex->memoria_mib <= 0 || ex->percentual < 0 || ex->percentual > 100)
        return falha("valores inválidos para o cenário");
    return 0;
}

static void calcular_paginas(execucao *ex)
{
    ex->pagina = sysconf(_SC_PAGESIZE);
    ex->tamanho = (size_t)ex->memoria_mib * 1024 * 1024;
    ex->total_paginas = (long)(ex->tamanho / (size_t)ex->pagina);
    ex->modificar = ex->total_paginas * ex->percentual / 100;
}

static int ler_campo(const char *linha, const char *nome, long *valor)
{
    size_t n = strlen(nome);

    if (strncmp(linha, nome, n) != 0)
        return 0;
    return sscanf(linha + n, "%ld", valor) == 1;
}

static FILE *abrir_proc(pid_t pid, const char *arquivo)
{
    char caminho[64];

    snprintf(caminho, sizeof caminho, "/proc/%d/%s", (int)pid, arquivo);
    return fopen(caminho, "r");
}

static int ler_status(pid_t pid, medida *m)
{
    FILE *f = abrir_proc(pid, "status");
    char linha[256];
    int achou = 0;

    if (!f)
        return -1;
    while (!achou && fgets(linha, sizeof linha, f))
        achou = ler_campo(linha, "VmSize:", &m->vmsize);
    fclose(f);
    return achou ? 0 : -1;
}

static int ler_rollup(pid_t pid, medida *m)
{
    FILE *f = abrir_proc(pid, "smaps_rollup");
    char linha[256];
    int achados = 0;

    if (!f)
        return -1;
    while (fgets(linha, sizeof linha, f)) {
        achados += ler_campo(linha, "Rss:", &m->rss);
        achados += ler_campo(linha, "Pss:", &m->pss);
        achados += ler_campo(linha, "Private_Dirty:", &m->private_dirty);
        achados += ler_campo(linha, "Shared_Dirty:", &m->shared_dirty);
    }
    fclose(f);
    return achados == 4 ? 0 : -1;
}

static int coletar(pid_t pid, medida *m)
{
    memset(m, 0, sizeof *m);
    if (ler_status(pid, m) || ler_rollup(pid, m))
        return -1;
    return 0;
}

static int registrar(historico *h, const char *etapa, const char *processo, pid_t pid)
{
    registro *r;

    if (h->total >= MAX_REGISTROS)
        return falha("registros demais");
    r = &h->itens[h->total];
    r->etapa = etapa;
    r->processo = processo;
    r->pid = pid;
    if (coletar(pid, &r->valores))
        return falha("não foi possível ler o /proc");
    h->total++;
    return 0;
}

static FILE *abrir_csv(const char *caminho, const char *cabecalho)
{
    FILE *f;
    int novo;

    if (mkdir(PASTA, 0755) != 0 && errno != EEXIST)
        return NULL;
    novo = access(caminho, F_OK) != 0;
    f = fopen(caminho, "a");
    if (f && novo)
        fprintf(f, "%s\n", cabecalho);
    return f;
}

static int gravar_medidas(const execucao *ex, const historico *h)
{
    FILE *f = abrir_csv(ARQ_MEMORIA,
        "cenario,modo,repeticao,etapa,processo,pid,vmsize_kib,rss_kib,pss_kib,private_dirty_kib,shared_dirty_kib");

    if (!f)
        return falha("não foi possível gravar " ARQ_MEMORIA);
    for (int i = 0; i < h->total; i++) {
        const registro *r = &h->itens[i];
        fprintf(f, "%s,%s,%ld,%s,%s,%d,%ld,%ld,%ld,%ld,%ld\n",
            ex->cenario, ex->modo, ex->repeticao, r->etapa, r->processo, (int)r->pid,
            r->valores.vmsize, r->valores.rss, r->valores.pss,
            r->valores.private_dirty, r->valores.shared_dirty);
    }
    return fclose(f) == 0 ? 0 : falha("não foi possível gravar " ARQ_MEMORIA);
}

static long soma_pss(const historico *h, const char *etapa)
{
    long soma = 0;

    for (int i = 0; i < h->total; i++)
        if (strcmp(h->itens[i].etapa, etapa) == 0)
            soma += h->itens[i].valores.pss;
    return soma;
}

static int gravar_resumo(const execucao *ex, const historico *h, const resultado *res)
{
    FILE *f = abrir_csv(ARQ_RESUMO,
        "cenario,modo,repeticao,memoria_mib,total_paginas,paginas_modificadas,tempo_escrita_ms,"
        "minor_faults,pss_antes_kib,pss_depois_kib,pai_paginas_modificadas,filho_paginas_modificadas");

    if (!f)
        return falha("não foi possível gravar " ARQ_RESUMO);
    fprintf(f, "%s,%s,%ld,%ld,%ld,%ld,%.3f,%ld,%ld,%ld,%ld,%ld\n",
        ex->cenario, ex->modo, ex->repeticao, ex->memoria_mib, ex->total_paginas, ex->modificar,
        res->filho.tempo_ms, res->filho.faltas,
        soma_pss(h, "apos_fork"), soma_pss(h, "apos_escrita"),
        res->pai.conta_dois, res->filho.paginas.conta_dois);
    return fclose(f) == 0 ? 0 : falha("não foi possível gravar " ARQ_RESUMO);
}

static double agora_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1000000.0;
}

static void escrever_paginas(volatile unsigned char *regiao, long pagina, long n, unsigned char valor)
{
    for (long i = 0; i < n; i++)
        regiao[i * pagina] = valor;
}

static volatile unsigned char *preparar_regiao(const execucao *ex, historico *h)
{
    int tipo = ex->compartilhada ? MAP_SHARED : MAP_PRIVATE;
    void *p = mmap(NULL, ex->tamanho, PROT_READ | PROT_WRITE, tipo | MAP_ANONYMOUS, -1, 0);
    volatile unsigned char *regiao = p;

    if (p == MAP_FAILED) {
        falha_sistema("mmap");
        return NULL;
    }
    if (registrar(h, "reservada", "pai", getpid()) == 0) {
        escrever_paginas(regiao, ex->pagina, ex->total_paginas, 1);
        if (registrar(h, "inicializada", "pai", getpid()) == 0)
            return regiao;
    }
    munmap(p, ex->tamanho);
    return NULL;
}

static long ler_paginas(volatile unsigned char *regiao, long pagina, long total)
{
    volatile long soma = 0;

    for (long i = 0; i < total; i++)
        soma += regiao[i * pagina];
    return soma;
}

static contagem contar_paginas(volatile unsigned char *regiao, long pagina, long total)
{
    contagem c = { 0, 0 };

    for (long i = 0; i < total; i++) {
        unsigned char valor = regiao[i * pagina];
        if (valor == 1)
            c.conta_um++;
        else if (valor == 2)
            c.conta_dois++;
    }
    return c;
}

static int escrever_tudo(int fd, const void *dados, size_t n)
{
    const char *p = dados;

    while (n > 0) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int ler_tudo(int fd, void *dados, size_t n)
{
    char *p = dados;

    while (n > 0) {
        ssize_t k = read(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int liberar(int fd)
{
    char sinal = 1;

    return escrever_tudo(fd, &sinal, 1);
}

static int esperar(int fd)
{
    char sinal;

    return ler_tudo(fd, &sinal, 1);
}

static int executar_filho(const execucao *ex, volatile unsigned char *regiao, int de_pai, int para_pai)
{
    struct rusage antes;
    struct rusage depois;
    double inicio;
    double fim;
    retorno r;

    if (ler_paginas(regiao, ex->pagina, ex->total_paginas) != ex->total_paginas) {
        falha("o filho encontrou páginas diferentes de 1 na leitura");
        return 3;
    }
    if (liberar(para_pai) || esperar(de_pai))
        return 4;
    getrusage(RUSAGE_SELF, &antes);
    inicio = agora_ms();
    escrever_paginas(regiao, ex->pagina, ex->modificar, 2);
    fim = agora_ms();
    getrusage(RUSAGE_SELF, &depois);
    if (liberar(para_pai) || esperar(de_pai))
        return 4;
    r.paginas = contar_paginas(regiao, ex->pagina, ex->total_paginas);
    r.faltas = depois.ru_minflt - antes.ru_minflt;
    r.tempo_ms = fim - inicio;
    if (escrever_tudo(para_pai, &r, sizeof r))
        return 4;
    return 0;
}

static int registrar_os_dois(historico *h, const char *etapa, pid_t filho)
{
    if (registrar(h, etapa, "pai", getpid()))
        return -1;
    return registrar(h, etapa, "filho", filho);
}

static int acompanhar_filho(const execucao *ex, historico *h, volatile unsigned char *regiao,
    pid_t filho, int de_filho, int para_filho, resultado *res)
{
    if (esperar(de_filho))
        return falha("o filho parou antes de terminar a leitura");
    if (registrar_os_dois(h, "apos_fork", filho))
        return -1;
    if (liberar(para_filho))
        return falha("não foi possível liberar o filho");
    if (esperar(de_filho))
        return falha("o filho parou antes de terminar a escrita");
    if (registrar_os_dois(h, "apos_escrita", filho))
        return -1;
    if (liberar(para_filho))
        return falha("não foi possível liberar o filho");
    res->pai = contar_paginas(regiao, ex->pagina, ex->total_paginas);
    if (ler_tudo(de_filho, &res->filho, sizeof res->filho))
        return falha("o filho não enviou a contagem");
    return 0;
}

static int coletar_filho(pid_t filho)
{
    int status;

    while (waitpid(filho, &status, 0) < 0)
        if (errno != EINTR)
            return falha_sistema("waitpid");
    if (!WIFEXITED(status))
        return falha("o filho terminou por sinal");
    if (WEXITSTATUS(status) != 0) {
        fprintf(stderr, "erro: o filho saiu com código %d\n", WEXITSTATUS(status));
        return -1;
    }
    return 0;
}

static int executar_processos(const execucao *ex, historico *h, volatile unsigned char *regiao, resultado *res)
{
    int pai_filho[2];
    int filho_pai[2];
    pid_t filho;
    int erro;

    if (pipe(pai_filho) != 0)
        return falha_sistema("pipe");
    if (pipe(filho_pai) != 0) {
        close(pai_filho[0]);
        close(pai_filho[1]);
        return falha_sistema("pipe");
    }
    filho = fork();
    if (filho < 0) {
        falha_sistema("fork");
        close(pai_filho[0]);
        close(pai_filho[1]);
        close(filho_pai[0]);
        close(filho_pai[1]);
        return -1;
    }
    if (filho == 0) {
        close(pai_filho[1]);
        close(filho_pai[0]);
        _exit(executar_filho(ex, regiao, pai_filho[0], filho_pai[1]));
    }
    close(pai_filho[0]);
    close(filho_pai[1]);
    erro = acompanhar_filho(ex, h, regiao, filho, filho_pai[0], pai_filho[1], res);
    if (erro)
        kill(filho, SIGKILL);
    if (coletar_filho(filho))
        erro = -1;
    close(pai_filho[1]);
    close(filho_pai[0]);
    return erro;
}

static void imprimir_processo(const char *nome, contagem c)
{
    printf("Processo %s:\n", nome);
    printf("Páginas com valor 1: %ld\n", c.conta_um);
    printf("Páginas com valor 2: %ld\n", c.conta_dois);
}

static void imprimir_resumo(const execucao *ex, const resultado *res)
{
    printf("Modo: %s\n", ex->compartilhada ? "SHARED" : "PRIVATE");
    printf("Memória reservada: %ld MiB\n", ex->memoria_mib);
    printf("Tamanho da página: %ld bytes\n", ex->pagina);
    printf("Total de páginas: %ld\n", ex->total_paginas);
    printf("Percentual de escrita: %ld%%\n", ex->percentual);
    printf("\n");
    imprimir_processo("pai", res->pai);
    printf("\n");
    imprimir_processo("filho", res->filho.paginas);
}

int main(int argc, char **argv)
{
    execucao ex;
    historico h = { .total = 0 };
    resultado res;
    volatile unsigned char *regiao;
    int erro;

    if (ler_argumentos(argc, argv, &ex)) {
        uso(argv[0]);
        return 1;
    }
    if (ler_cenario(&ex))
        return 1;
    calcular_paginas(&ex);
    signal(SIGPIPE, SIG_IGN);
    if (registrar(&h, "inicial", "pai", getpid()))
        return 2;
    regiao = preparar_regiao(&ex, &h);
    if (!regiao)
        return 2;
    erro = executar_processos(&ex, &h, regiao, &res);
    if (munmap((void *)regiao, ex.tamanho) != 0) {
        falha_sistema("munmap");
        return 2;
    }
    if (erro)
        return 2;
    if (gravar_medidas(&ex, &h) || gravar_resumo(&ex, &h, &res))
        return 2;
    imprimir_resumo(&ex, &res);
    return 0;
}
