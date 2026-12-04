#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

static void imprimir_cabecalho(const execucao *ex)
{
    printf("Modo: %s\n", ex->compartilhada ? "SHARED" : "PRIVATE");
    printf("Memória reservada: %ld MiB\n", ex->memoria_mib);
    printf("Tamanho da página: %ld bytes\n", ex->pagina);
    printf("Total de páginas: %ld\n", ex->total_paginas);
    printf("Percentual de escrita: %ld%%\n", ex->percentual);
}

int main(int argc, char **argv)
{
    execucao ex;

    if (ler_argumentos(argc, argv, &ex)) {
        uso(argv[0]);
        return 1;
    }
    if (ler_cenario(&ex))
        return 1;
    calcular_paginas(&ex);
    imprimir_cabecalho(&ex);
    return 0;
}
