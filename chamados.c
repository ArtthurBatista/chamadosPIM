/*  Sistema de Controle de Chamados  */

#include <windows.h>
#include <sql.h>
#include <sqlext.h>
#include <stdio.h>
#include <string.h>

#define STRING_CONEXAO \
    "DRIVER={ODBC Driver 17 for SQL Server};" \
    "SERVER=localhost;"                       \
    "DATABASE=ControleChamados;"              \
    "Trusted_Connection=yes;"                 \
    "TrustServerCertificate=yes;"

/* ids da tabela Perfil (INSERTs iniciais do chamados_sqlserver.sql) */
#define PERFIL_ADMIN    1
#define PERFIL_TECNICO  2
#define PERFIL_CLIENTE  3

/* ids da tabela Status */
#define STATUS_ABERTO   1
#define STATUS_FECHADO  5

#define MAX_OPCOES       50
#define TENTATIVAS_SENHA 3

#define TAM_NOME       101
#define TAM_EMAIL      151
#define TAM_SETOR      101
#define TAM_PERFIL     51
#define TAM_SENHA      65
#define TAM_CPF        12      /* 11 números + '\0' */
#define TAM_TITULO     151
#define TAM_DESCRICAO  1001

/* Hash da senha calculado pelo SQL Server: SHA-256 de "email:senha".
   Parâmetros, nesta ordem: email, senha.
   O 03_usuarios_iniciais.sql usa exatamente a mesma fórmula. */
#define SQL_HASH_SENHA \
    "CONVERT(NVARCHAR(255), HASHBYTES('SHA2_256', " \
    "CONCAT(LOWER(?), N':', CONVERT(NVARCHAR(100), ?))), 2)"

static SQLHENV env = SQL_NULL_HENV;
static SQLHDBC dbc = SQL_NULL_HDBC;

typedef struct {
    int  id_usuario;
    int  id_perfil;
    char nome[TAM_NOME];
    char email[TAM_EMAIL];
    char cpf[TAM_CPF];
    char setor[TAM_SETOR];
    char perfil[TAM_PERFIL];
} Usuario;

typedef struct {
    int  id_chamado;
    int  id_solicitante;
    int  id_tecnico;           /* 0 = ninguém assumiu ainda */
    int  id_status;
    int  id_setor_destino;
    char data_abertura[20];
    char data_fechamento[20];
    char solicitante[TAM_NOME];
    char email[TAM_EMAIL];
    char setor_origem[TAM_SETOR];
    char setor_destino[TAM_SETOR];
    char titulo[TAM_TITULO];
    char descricao[TAM_DESCRICAO];
    char status[31];
    char tecnico[TAM_NOME];
    char solucao[TAM_DESCRICAO];
} Chamado;

/* Quem fez login. Tudo o que o programa permite depende de logado.id_perfil */
static Usuario logado;

/* =========================================================
   Banco de dados
   ========================================================= */

void mostrar_erro(SQLSMALLINT tipo, SQLHANDLE handle) {
    SQLCHAR     estado[6], mensagem[512];
    SQLINTEGER  codigo;
    SQLSMALLINT tamanho, i = 1;

    while (SQLGetDiagRec(tipo, handle, i, estado, &codigo,
                         mensagem, sizeof mensagem, &tamanho) == SQL_SUCCESS) {
        printf("  [%s] %s\n", estado, mensagem);
        i++;
    }
}

int conectar(void) {
    SQLRETURN ret;

    SQLAllocHandle(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &env);
    SQLSetEnvAttr(env, SQL_ATTR_ODBC_VERSION, (SQLPOINTER)SQL_OV_ODBC3, 0);
    SQLAllocHandle(SQL_HANDLE_DBC, env, &dbc);

    ret = SQLDriverConnect(dbc, NULL, (SQLCHAR *)STRING_CONEXAO, SQL_NTS,
                           NULL, 0, NULL, SQL_DRIVER_NOPROMPT);
    if (!SQL_SUCCEEDED(ret)) {
        printf("Falha ao conectar no banco:\n");
        mostrar_erro(SQL_HANDLE_DBC, dbc);
        return 0;
    }
    return 1;
}

void desconectar(void) {
    SQLDisconnect(dbc);
    SQLFreeHandle(SQL_HANDLE_DBC, dbc);
    SQLFreeHandle(SQL_HANDLE_ENV, env);
}

/* Cria um comando novo; cada operação usa o seu e libera no fim */
SQLHSTMT novo_comando(void) {
    SQLHSTMT stmt = SQL_NULL_HSTMT;
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
    return stmt;
}

/* Liga um texto ao "?" de número 'pos' */
void parametro_texto(SQLHSTMT stmt, int pos, char *valor, int tamanho_coluna, SQLLEN *ind) {
    *ind = SQL_NTS;
    SQLBindParameter(stmt, (SQLUSMALLINT)pos, SQL_PARAM_INPUT, SQL_C_CHAR, SQL_WVARCHAR,
                     tamanho_coluna, 0, valor, 0, ind);
}

/* Liga um inteiro ao "?" de número 'pos' */
void parametro_int(SQLHSTMT stmt, int pos, SQLINTEGER *valor) {
    SQLBindParameter(stmt, (SQLUSMALLINT)pos, SQL_PARAM_INPUT, SQL_C_SLONG, SQL_INTEGER,
                     0, 0, valor, 0, NULL);
}

/* Lê um texto da coluna 'col' da linha atual */
void ler_coluna_texto(SQLHSTMT stmt, int col, char *destino, int tamanho) {
    SQLLEN ind;
    destino[0] = '\0';
    SQLGetData(stmt, (SQLUSMALLINT)col, SQL_C_CHAR, destino, tamanho, &ind);
    if (ind == SQL_NULL_DATA) destino[0] = '\0';
}

/* Lê um número da coluna 'col' da linha atual */
int ler_coluna_int(SQLHSTMT stmt, int col) {
    SQLINTEGER valor = 0;
    SQLLEN ind;
    SQLGetData(stmt, (SQLUSMALLINT)col, SQL_C_SLONG, &valor, 0, &ind);
    return (int)valor;
}

/* Resultado de UPDATE: quando nenhuma linha é alterada o ODBC
   devolve SQL_NO_DATA, que não é erro */
int executou(SQLRETURN ret) {
    return SQL_SUCCEEDED(ret) || ret == SQL_NO_DATA;
}

/* =========================================================
   Entrada de dados
   ========================================================= */

/* Lê uma linha; pode ficar vazia (só Enter) */
void ler_linha(const char *rotulo, char *destino, int tamanho) {
    printf("%s", rotulo);
    if (fgets(destino, tamanho, stdin) == NULL) {
        destino[0] = '\0';
        return;
    }
    /* Se a pessoa digitou mais do que cabe, descarta o resto da linha */
    if (strchr(destino, '\n') == NULL) {
        int c = getchar();
        while (c != '\n' && c != EOF)
            c = getchar();
    }
    destino[strcspn(destino, "\n")] = '\0';
}

/* Lê uma linha obrigatória: repete enquanto vier vazia */
void ler_texto(const char *rotulo, char *destino, int tamanho) {
    do {
        ler_linha(rotulo, destino, tamanho);
        if (destino[0] == '\0') printf("  Campo obrigatório.\n");
    } while (destino[0] == '\0');
}

/* Lê o número de uma opção de menu (-1 se não for número) */
int ler_opcao(void) {
    char linha[16];
    int  op;
    if (fgets(linha, sizeof linha, stdin) == NULL) return 0;
    if (sscanf(linha, "%d", &op) != 1) return -1;
    return op;
}

/* Lê uma resposta S/N. Devolve 1 para Sim. */
int confirmar(const char *pergunta) {
    char resp[8];
    ler_texto(pergunta, resp, sizeof resp);
    return resp[0] == 'S' || resp[0] == 's';
}

/* Mostra "id. nome" de cada linha do SELECT (2 colunas: id, nome)
   e devolve o id digitado (0 = erro) */
int escolher_da_tabela(const char *sql, const char *pergunta) {
    int  ids[MAX_OPCOES];
    int  qtd = 0;
    char nome[TAM_NOME];

    SQLHSTMT stmt = novo_comando();
    if (!SQL_SUCCEEDED(SQLExecDirect(stmt, (SQLCHAR *)sql, SQL_NTS))) {
        mostrar_erro(SQL_HANDLE_STMT, stmt);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
        return 0;
    }

    printf("\n%s\n\n", pergunta);
    while (qtd < MAX_OPCOES && SQLFetch(stmt) == SQL_SUCCESS) {
        ids[qtd] = ler_coluna_int(stmt, 1);
        ler_coluna_texto(stmt, 2, nome, sizeof nome);
        printf("%d. %s\n", ids[qtd], nome);      /* número = id do banco */
        qtd++;
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);

    if (qtd == 0) {
        printf("Nenhuma opção cadastrada no banco.\n");
        return 0;
    }

    /* Repete até digitar um id que esteja na lista */
    while (1) {
        printf("\n(Digite o número correspondente): ");
        int op = ler_opcao();
        for (int i = 0; i < qtd; i++)
            if (ids[i] == op)
                return op;
        printf("Opção inválida.");
    }
}

int escolher_setor(const char *pergunta) {
    return escolher_da_tabela("SELECT id_setor, nome FROM Setor ORDER BY id_setor", pergunta);
}

int escolher_perfil(const char *pergunta) {
    return escolher_da_tabela("SELECT id_perfil, nome FROM Perfil ORDER BY id_perfil", pergunta);
}

/* =========================================================
   Validação de e-mail e CPF
   ========================================================= */

/* Formato mínimo: algo@algo.algo, sem espaços e com um só '@' */
int email_valido(const char *email) {
    const char *arroba = strchr(email, '@');
    if (arroba == NULL || arroba == email) return 0;
    if (strchr(arroba + 1, '@') != NULL)   return 0;
    if (strchr(email, ' ') != NULL)        return 0;

    const char *ponto = strrchr(arroba, '.');
    return ponto != NULL && ponto > arroba + 1 && ponto[1] != '\0';
}

/* CPF válido = exatamente 11 números */
int cpf_valido(const char *cpf) {
    if (strlen(cpf) != 11) return 0;
    for (int i = 0; i < 11; i++)
        if (cpf[i] < '0' || cpf[i] > '9')
            return 0;
    return 1;
}

/* Devolve 1 se algum usuário já tem esse CPF */
int cpf_cadastrado(char *cpf) {
    SQLLEN ind;
    int achou = 0;

    SQLHSTMT stmt = novo_comando();
    parametro_texto(stmt, 1, cpf, TAM_CPF - 1, &ind);
    if (SQL_SUCCEEDED(SQLExecDirect(stmt, (SQLCHAR *)
            "SELECT 1 FROM Usuario WHERE cpf = ?", SQL_NTS)))
        achou = (SQLFetch(stmt) == SQL_SUCCESS);
    else
        mostrar_erro(SQL_HANDLE_STMT, stmt);
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    return achou;
}

/* Pede o e-mail até vir num formato válido */
void ler_email(char *email) {
    while (1) {
        ler_texto("E-mail: ", email, TAM_EMAIL);
        if (email_valido(email)) return;
        printf("  E-mail inválido. Exemplo: nome@empresa.com\n");
    }
}

/* Pede o CPF até vir um válido e que ainda não esteja cadastrado */
void ler_cpf(char *cpf) {
    char entrada[32];
    while (1) {
        ler_texto("CPF (só números): ", entrada, sizeof entrada);
        if (!cpf_valido(entrada)) {
            printf("  CPF inválido. Digite os 11 números, sem ponto e sem traço.\n");
        } else if (cpf_cadastrado(entrada)) {
            printf("  Já existe um usuário com esse CPF.\n");
        } else {
            strcpy(cpf, entrada);
            return;
        }
    }
}

/* Pede a senha duas vezes até as duas baterem */
void definir_senha(char *senha) {
    char confirmacao[TAM_SENHA];
    while (1) {
        ler_texto("Senha: ", senha, TAM_SENHA);
        ler_texto("Confirme a senha: ", confirmacao, TAM_SENHA);
        if (strcmp(senha, confirmacao) == 0) return;
        printf("As senhas não conferem. Tente de novo.\n");
    }
}

/* =========================================================
   Usuários
   ========================================================= */

/* Procura o e-mail no banco. Devolve 1 se achou. */
int buscar_usuario(const char *email, Usuario *u) {
    int achou = 0;
    SQLLEN ind;
    char email_param[TAM_EMAIL];
    strcpy(email_param, email);

    SQLHSTMT stmt = novo_comando();
    parametro_texto(stmt, 1, email_param, TAM_EMAIL - 1, &ind);

    SQLRETURN ret = SQLExecDirect(stmt, (SQLCHAR *)
        "SELECT u.id_usuario, u.nome, u.email, s.nome, u.id_perfil, p.nome "
        "FROM Usuario u "
        "JOIN Setor  s ON s.id_setor  = u.id_setor "
        "JOIN Perfil p ON p.id_perfil = u.id_perfil "
        "WHERE u.email = ?", SQL_NTS);

    if (!SQL_SUCCEEDED(ret)) {
        mostrar_erro(SQL_HANDLE_STMT, stmt);
    } else if (SQLFetch(stmt) == SQL_SUCCESS) {
        u->id_usuario = ler_coluna_int(stmt, 1);
        ler_coluna_texto(stmt, 2, u->nome,   sizeof u->nome);
        ler_coluna_texto(stmt, 3, u->email,  sizeof u->email);
        ler_coluna_texto(stmt, 4, u->setor,  sizeof u->setor);
        u->id_perfil  = ler_coluna_int(stmt, 5);
        ler_coluna_texto(stmt, 6, u->perfil, sizeof u->perfil);
        achou = 1;
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    return achou;
}

/* Confere a senha no próprio banco (o hash nunca sai do SQL Server) */
int senha_confere(Usuario *u, char *senha) {
    SQLLEN ind_email, ind_senha;
    SQLINTEGER id = u->id_usuario;
    int ok = 0;

    SQLHSTMT stmt = novo_comando();
    parametro_int  (stmt, 1, &id);
    parametro_texto(stmt, 2, u->email, TAM_EMAIL - 1, &ind_email);
    parametro_texto(stmt, 3, senha,    TAM_SENHA - 1, &ind_senha);

    SQLRETURN ret = SQLExecDirect(stmt, (SQLCHAR *)
        "SELECT 1 FROM Usuario "
        "WHERE id_usuario = ? AND senha_hash = " SQL_HASH_SENHA, SQL_NTS);

    if (!SQL_SUCCEEDED(ret))
        mostrar_erro(SQL_HANDLE_STMT, stmt);
    else if (SQLFetch(stmt) == SQL_SUCCESS)
        ok = 1;

    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    return ok;
}

/* Grava um usuário novo (nome, e-mail e CPF vêm do próprio 'u').
   Devolve 1 se deu certo. */
int cadastrar_usuario(Usuario *u, int id_perfil, int id_setor, char *senha) {
    SQLLEN ind_nome, ind_email, ind_cpf, ind_email2, ind_senha;
    SQLINTEGER setor  = id_setor;
    SQLINTEGER perfil = id_perfil;
    int ok = 0;

    SQLHSTMT stmt = novo_comando();
    parametro_texto(stmt, 1, u->nome,  TAM_NOME - 1,  &ind_nome);
    parametro_texto(stmt, 2, u->email, TAM_EMAIL - 1, &ind_email);
    parametro_texto(stmt, 3, u->cpf,   TAM_CPF - 1,   &ind_cpf);
    parametro_int  (stmt, 4, &perfil);
    parametro_int  (stmt, 5, &setor);
    parametro_texto(stmt, 6, u->email, TAM_EMAIL - 1, &ind_email2);
    parametro_texto(stmt, 7, senha,    TAM_SENHA - 1, &ind_senha);

    /* OUTPUT INSERTED devolve o id gerado pelo IDENTITY */
    SQLRETURN ret = SQLExecDirect(stmt, (SQLCHAR *)
        "INSERT INTO Usuario (nome, email, cpf, id_perfil, id_setor, senha_hash) "
        "OUTPUT INSERTED.id_usuario "
        "VALUES (?, ?, ?, ?, ?, " SQL_HASH_SENHA ")", SQL_NTS);

    if (!SQL_SUCCEEDED(ret)) {
        printf("Erro ao cadastrar:\n");
        mostrar_erro(SQL_HANDLE_STMT, stmt);
    } else if (SQLFetch(stmt) == SQL_SUCCESS) {
        u->id_usuario = ler_coluna_int(stmt, 1);
        ok = 1;
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    return ok;
}

/* =========================================================
   Entrar e Primeiro acesso
   - Entrar: e-mail e senha de quem já tem cadastro.
   - Primeiro acesso: a própria pessoa se cadastra, sempre
     como Cliente. Técnicos e administradores são cadastrados
     pelo administrador.
   ========================================================= */

int entrar(void) {
    char senha[TAM_SENHA];
    int  tentativa;

    memset(&logado, 0, sizeof logado);

    printf("\n--- Entrar ---\n");
    ler_texto("E-mail: ", logado.email, TAM_EMAIL);

    if (!buscar_usuario(logado.email, &logado)) {
        printf("E-mail não cadastrado. Use a opção Primeiro acesso.\n");
        return 0;
    }

    for (tentativa = 1; tentativa <= TENTATIVAS_SENHA; tentativa++) {
        ler_texto("Senha: ", senha, TAM_SENHA);
        if (senha_confere(&logado, senha)) {
            printf("\nBem-vindo, %s (%s - %s).\n", logado.nome, logado.perfil, logado.setor);
            return 1;
        }
        printf("Senha incorreta.\n");
    }

    printf("Número de tentativas esgotado.\n");
    return 0;
}

int primeiro_acesso(void) {
    Usuario existente;
    char    senha[TAM_SENHA];

    memset(&logado, 0, sizeof logado);

    printf("\n--- Primeiro acesso ---\n");
    ler_email(logado.email);

    if (buscar_usuario(logado.email, &existente)) {
        printf("Este e-mail já está cadastrado. Use a opção Entrar.\n");
        return 0;
    }

    ler_texto("Nome: ", logado.nome, TAM_NOME);
    ler_cpf(logado.cpf);

    int id_setor = escolher_setor("Qual é o seu setor?");
    if (id_setor == 0) return 0;

    printf("\nCrie uma senha para entrar no sistema.\n");
    definir_senha(senha);

    if (!cadastrar_usuario(&logado, PERFIL_CLIENTE, id_setor, senha)) return 0;

    buscar_usuario(logado.email, &logado);   /* recarrega com setor e perfil */
    printf("\nCadastro concluído. Bem-vindo, %s.\n", logado.nome);
    return 1;
}

/* =========================================================
   Usuários (somente Administrador)
   ========================================================= */

void cadastrar_usuario_admin(void) {
    Usuario novo, existente;
    char    senha[TAM_SENHA];

    memset(&novo, 0, sizeof novo);
    printf("\n--- Cadastrar usuário ---\n");
    ler_email(novo.email);

    if (buscar_usuario(novo.email, &existente)) {
        printf("Já existe um usuário com esse e-mail: %s (%s).\n",
               existente.nome, existente.perfil);
        return;
    }

    ler_texto("Nome: ", novo.nome, TAM_NOME);
    ler_cpf(novo.cpf);

    int id_perfil = escolher_perfil("Qual é o perfil?");
    if (id_perfil == 0) return;

    int id_setor = escolher_setor("Qual é o setor?");
    if (id_setor == 0) return;

    definir_senha(senha);

    if (cadastrar_usuario(&novo, id_perfil, id_setor, senha))
        printf("Usuário #%d cadastrado com sucesso.\n", novo.id_usuario);
}

/* Mostra todos os usuários e devolve quantos são */
int listar_usuarios(void) {
    char nome[TAM_NOME], email[TAM_EMAIL], cpf[TAM_CPF];
    char perfil[TAM_PERFIL], setor[TAM_SETOR];
    int  total = 0;

    SQLHSTMT stmt = novo_comando();
    SQLRETURN ret = SQLExecDirect(stmt, (SQLCHAR *)
        "SELECT u.id_usuario, u.nome, u.email, u.cpf, p.nome, s.nome "
        "FROM Usuario u "
        "JOIN Perfil p ON p.id_perfil = u.id_perfil "
        "JOIN Setor  s ON s.id_setor  = u.id_setor "
        "ORDER BY u.id_usuario", SQL_NTS);

    if (!SQL_SUCCEEDED(ret)) {
        printf("Erro ao consultar:\n");
        mostrar_erro(SQL_HANDLE_STMT, stmt);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
        return 0;
    }

    printf("\n============== Usuários ==============\n");
    while (SQLFetch(stmt) == SQL_SUCCESS) {
        int id = ler_coluna_int(stmt, 1);
        ler_coluna_texto(stmt, 2, nome,   sizeof nome);
        ler_coluna_texto(stmt, 3, email,  sizeof email);
        ler_coluna_texto(stmt, 4, cpf,    sizeof cpf);
        ler_coluna_texto(stmt, 5, perfil, sizeof perfil);
        ler_coluna_texto(stmt, 6, setor,  sizeof setor);

        if (cpf[0] == '\0') strcpy(cpf, "-");
        printf("#%d  %s <%s>\n", id, nome, email);
        printf("     CPF: %s  |  %s  |  %s\n", cpf, perfil, setor);
        total++;
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);

    printf("Total: %d usuário(s).\n", total);
    return total;
}

/* Edita um usuário escolhido pelo número da lista.
   - Nome: Enter mantém o atual.
   - O e-mail não muda, porque faz parte do cálculo da senha.
   - O administrador não muda o próprio perfil. */
void editar_usuario(void) {
    char    email[TAM_EMAIL], novo_nome[TAM_NOME], senha[TAM_SENHA];
    Usuario u;
    int     id_setor = 0;

    printf("\n--- Editar usuário ---\n");
    printf("Número do usuário: ");
    SQLINTEGER id = ler_opcao();
    if (id <= 0) {
        printf("Número inválido.\n");
        return;
    }

    /* Descobre o e-mail e o setor e carrega o usuário completo */
    email[0] = '\0';
    SQLHSTMT stmt = novo_comando();
    parametro_int(stmt, 1, &id);
    if (SQL_SUCCEEDED(SQLExecDirect(stmt, (SQLCHAR *)
            "SELECT email, id_setor FROM Usuario WHERE id_usuario = ?", SQL_NTS))
        && SQLFetch(stmt) == SQL_SUCCESS) {
        ler_coluna_texto(stmt, 1, email, sizeof email);
        id_setor = ler_coluna_int(stmt, 2);
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);

    if (email[0] == '\0' || !buscar_usuario(email, &u)) {
        printf("Usuário #%d não encontrado.\n", (int)id);
        return;
    }

    printf("\nUsuário #%d (como está agora)\n", (int)id);
    printf("Nome:   %s\n", u.nome);
    printf("E-mail: %s\n", u.email);
    printf("Perfil: %s\n", u.perfil);
    printf("Setor:  %s\n", u.setor);

    /* Novos valores */
    printf("\nDigite o novo nome ou só Enter para manter.\n");
    ler_linha("Nome: ", novo_nome, TAM_NOME);
    if (novo_nome[0] == '\0') strcpy(novo_nome, u.nome);

    SQLINTEGER novo_setor = id_setor;
    if (confirmar("Alterar o setor? (S/N): ")) {
        novo_setor = escolher_setor("Qual é o novo setor?");
        if (novo_setor == 0) return;
    }

    SQLINTEGER novo_perfil = u.id_perfil;
    if (id == logado.id_usuario) {
        printf("(Você não pode alterar o seu próprio perfil.)\n");
    } else if (confirmar("Alterar o perfil? (S/N): ")) {
        novo_perfil = escolher_perfil("Qual é o novo perfil?");
        if (novo_perfil == 0) return;
    }

    int trocar_senha = confirmar("Definir uma nova senha? (S/N): ");
    if (trocar_senha)
        definir_senha(senha);

    /* Grava: com ou sem a senha nova */
    SQLLEN ind_nome, ind_email, ind_senha;
    SQLRETURN ret;

    stmt = novo_comando();
    parametro_texto(stmt, 1, novo_nome, TAM_NOME - 1, &ind_nome);
    parametro_int  (stmt, 2, &novo_setor);
    parametro_int  (stmt, 3, &novo_perfil);
    if (trocar_senha) {
        parametro_texto(stmt, 4, u.email, TAM_EMAIL - 1, &ind_email);
        parametro_texto(stmt, 5, senha,   TAM_SENHA - 1, &ind_senha);
        parametro_int  (stmt, 6, &id);
        ret = SQLExecDirect(stmt, (SQLCHAR *)
            "UPDATE Usuario SET nome = ?, id_setor = ?, id_perfil = ?, "
            "senha_hash = " SQL_HASH_SENHA " WHERE id_usuario = ?", SQL_NTS);
    } else {
        parametro_int(stmt, 4, &id);
        ret = SQLExecDirect(stmt, (SQLCHAR *)
            "UPDATE Usuario SET nome = ?, id_setor = ?, id_perfil = ? "
            "WHERE id_usuario = ?", SQL_NTS);
    }

    if (!executou(ret)) {
        printf("Erro ao editar o usuário:\n");
        mostrar_erro(SQL_HANDLE_STMT, stmt);
    } else {
        printf("Usuário #%d atualizado.\n", (int)id);
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
}

/* Administrador: lista os usuários e oferece editar um deles */
void usuarios_admin(void) {
    int opcao;
    do {
        if (listar_usuarios() == 0)
            return;

        printf("\n1 - Editar um usuário\n");
        printf("0 - Voltar\n");
        printf("Opção: ");
        opcao = ler_opcao();

        if (opcao == 1)
            editar_usuario();
        else if (opcao != 0)
            printf("Opção inválida.\n");
    } while (opcao != 0);
}

/* =========================================================
   Chamados: ler do banco e mostrar na tela
   Todas as consultas usam o mesmo SELECT, então as colunas
   chegam sempre na mesma ordem e ler_chamado() serve para
   qualquer uma delas.
   ========================================================= */

#define SELECT_CHAMADOS                                        \
    "SELECT c.id_chamado, "                                    \
    "       FORMAT(c.data_abertura, 'dd/MM/yyyy HH:mm'), "     \
    "       u.nome, u.email, so.nome, sd.nome, "               \
    "       c.titulo, c.descricao, st.nome, "                  \
    "       FORMAT(c.data_fechamento, 'dd/MM/yyyy HH:mm'), "   \
    "       t.nome, c.solucao, "                               \
    "       c.id_solicitante, ISNULL(c.id_tecnico, 0), "       \
    "       c.id_status, ISNULL(c.id_setor_destino, 0) "       \
    "FROM Chamado c "                                          \
    "JOIN Usuario u       ON u.id_usuario = c.id_solicitante " \
    "JOIN Setor so        ON so.id_setor  = u.id_setor "       \
    "JOIN Status st       ON st.id_status = c.id_status "      \
    "LEFT JOIN Setor sd   ON sd.id_setor  = c.id_setor_destino " \
    "LEFT JOIN Usuario t  ON t.id_usuario = c.id_tecnico "

/* Copia a linha atual do SELECT_CHAMADOS para a struct.
   As colunas precisam ser lidas na ordem do SELECT. */
void ler_chamado(SQLHSTMT stmt, Chamado *c) {
    c->id_chamado = ler_coluna_int(stmt, 1);
    ler_coluna_texto(stmt, 2,  c->data_abertura,   sizeof c->data_abertura);
    ler_coluna_texto(stmt, 3,  c->solicitante,     sizeof c->solicitante);
    ler_coluna_texto(stmt, 4,  c->email,           sizeof c->email);
    ler_coluna_texto(stmt, 5,  c->setor_origem,    sizeof c->setor_origem);
    ler_coluna_texto(stmt, 6,  c->setor_destino,   sizeof c->setor_destino);
    ler_coluna_texto(stmt, 7,  c->titulo,          sizeof c->titulo);
    ler_coluna_texto(stmt, 8,  c->descricao,       sizeof c->descricao);
    ler_coluna_texto(stmt, 9,  c->status,          sizeof c->status);
    ler_coluna_texto(stmt, 10, c->data_fechamento, sizeof c->data_fechamento);
    ler_coluna_texto(stmt, 11, c->tecnico,         sizeof c->tecnico);
    ler_coluna_texto(stmt, 12, c->solucao,         sizeof c->solucao);
    c->id_solicitante   = ler_coluna_int(stmt, 13);
    c->id_tecnico       = ler_coluna_int(stmt, 14);
    c->id_status        = ler_coluna_int(stmt, 15);
    c->id_setor_destino = ler_coluna_int(stmt, 16);
}

void mostrar_chamado(Chamado *c) {
    printf("\nChamado #%d  -  aberto em %s  -  %s\n", c->id_chamado, c->data_abertura, c->status);
    printf("De:      %s <%s> - %s\n", c->solicitante, c->email, c->setor_origem);
    printf("Para:    %s\n", c->setor_destino);

    if (c->id_status != STATUS_FECHADO) {
        if (c->id_tecnico == 0)
            printf("Técnico: (ninguém assumiu ainda)\n");
        else
            printf("Técnico: %s\n", c->tecnico);
    }

    printf("Assunto: %s\n", c->titulo);
    printf("Problema:\n  %s\n", c->descricao);

    if (c->id_status == STATUS_FECHADO) {
        printf("Fechado em %s por %s\n", c->data_fechamento, c->tecnico);
        printf("Solução:\n  %s\n", c->solucao);
    }
    printf("--------------------------------------\n");
}

/* Pede o número do chamado e carrega do banco. O Cliente só
   "enxerga" os chamados dele: o de outra pessoa aparece como
   não encontrado. Devolve 1 se achou. */
int pedir_chamado(const char *titulo, Chamado *c) {
    printf("\n--- %s ---\n", titulo);
    printf("Número do chamado: ");
    SQLINTEGER id = ler_opcao();
    if (id <= 0) {
        printf("Número inválido.\n");
        return 0;
    }

    int achou = 0;
    SQLHSTMT stmt = novo_comando();
    parametro_int(stmt, 1, &id);
    SQLRETURN ret = SQLExecDirect(stmt, (SQLCHAR *)
        SELECT_CHAMADOS "WHERE c.id_chamado = ?", SQL_NTS);

    if (!SQL_SUCCEEDED(ret)) {
        printf("Erro ao consultar:\n");
        mostrar_erro(SQL_HANDLE_STMT, stmt);
    } else if (SQLFetch(stmt) == SQL_SUCCESS) {
        ler_chamado(stmt, c);
        achou = 1;
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);

    if (logado.id_perfil == PERFIL_CLIENTE && achou && c->id_solicitante != logado.id_usuario)
        achou = 0;

    if (!achou)
        printf("Chamado #%d não encontrado.\n", (int)id);
    return achou;
}

/* =========================================================
   Consultar chamados
   - LISTAR_MEUS:         Cliente - os que ele abriu (todos os status)
   - LISTAR_ABERTOS:      Técnico / Administrador - todos os abertos
   - LISTAR_ATENDIMENTOS: Técnico - os abertos que ele assumiu
   - LISTAR_FECHADOS:     Técnico / Administrador - todos os fechados,
                          com quem fechou e a solução
   ========================================================= */

#define LISTAR_MEUS          1
#define LISTAR_ABERTOS       2
#define LISTAR_ATENDIMENTOS  3
#define LISTAR_FECHADOS      4

/* Mostra os chamados e devolve quantos foram listados */
int listar_chamados(int modo) {
    Chamado    c;
    int        encontrados = 0;
    SQLINTEGER usuario = logado.id_usuario;
    SQLINTEGER aberto  = STATUS_ABERTO;
    SQLINTEGER fechado = STATUS_FECHADO;
    SQLRETURN  ret;

    SQLHSTMT stmt = novo_comando();
    if (modo == LISTAR_MEUS) {
        /* O filtro é feito no próprio SELECT: o cliente nunca recebe
           chamados de outras pessoas */
        parametro_int(stmt, 1, &usuario);
        ret = SQLExecDirect(stmt, (SQLCHAR *)
            SELECT_CHAMADOS
            "WHERE c.id_solicitante = ? "
            "ORDER BY c.data_abertura DESC", SQL_NTS);
        printf("\n=========== Meus chamados ===========\n");
    } else if (modo == LISTAR_ATENDIMENTOS) {
        parametro_int(stmt, 1, &usuario);
        parametro_int(stmt, 2, &aberto);
        ret = SQLExecDirect(stmt, (SQLCHAR *)
            SELECT_CHAMADOS
            "WHERE c.id_tecnico = ? AND c.id_status = ? "
            "ORDER BY c.data_abertura", SQL_NTS);
        printf("\n========== Meus atendimentos ==========\n");
    } else if (modo == LISTAR_FECHADOS) {
        parametro_int(stmt, 1, &fechado);
        ret = SQLExecDirect(stmt, (SQLCHAR *)
            SELECT_CHAMADOS
            "WHERE c.id_status = ? "
            "ORDER BY c.data_fechamento DESC", SQL_NTS);
        printf("\n========== Chamados fechados ==========\n");
    } else {
        parametro_int(stmt, 1, &aberto);
        ret = SQLExecDirect(stmt, (SQLCHAR *)
            SELECT_CHAMADOS
            "WHERE c.id_status = ? "
            "ORDER BY c.data_abertura", SQL_NTS);
        printf("\n========== Chamados abertos ==========\n");
    }

    if (!SQL_SUCCEEDED(ret)) {
        printf("Erro ao consultar:\n");
        mostrar_erro(SQL_HANDLE_STMT, stmt);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
        return 0;
    }

    while (SQLFetch(stmt) == SQL_SUCCESS) {
        ler_chamado(stmt, &c);
        mostrar_chamado(&c);
        encontrados++;
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);

    if (encontrados == 0)
        printf("Nenhum chamado encontrado.\n");
    else
        printf("Total: %d chamado(s).\n", encontrados);

    return encontrados;
}

/* =========================================================
   Abrir chamado (formato de e-mail) - todos os perfis
   ========================================================= */

void abrir_chamado(void) {
    char titulo[TAM_TITULO];
    char descricao[TAM_DESCRICAO];

    printf("\n--- Novo chamado ---\n");
    printf("De: %s <%s> - %s\n", logado.nome, logado.email, logado.setor);

    int id_destino = escolher_setor("Qual setor de envio?");
    if (id_destino == 0) return;

    ler_texto("Assunto: ", titulo, TAM_TITULO);
    ler_texto("Descreva o problema:\n> ", descricao, TAM_DESCRICAO);

    SQLLEN ind_tit, ind_desc;
    SQLINTEGER solicitante = logado.id_usuario;
    SQLINTEGER destino     = id_destino;

    SQLHSTMT stmt = novo_comando();
    parametro_texto(stmt, 1, titulo,    TAM_TITULO - 1,    &ind_tit);
    parametro_texto(stmt, 2, descricao, TAM_DESCRICAO - 1, &ind_desc);
    parametro_int  (stmt, 3, &solicitante);
    parametro_int  (stmt, 4, &destino);

    /* data_abertura, id_status (Aberto) e id_prioridade (Média)
       são preenchidos pelos DEFAULTs do banco */
    SQLRETURN ret = SQLExecDirect(stmt, (SQLCHAR *)
        "INSERT INTO Chamado (titulo, descricao, id_solicitante, id_setor_destino) "
        "OUTPUT INSERTED.id_chamado "
        "VALUES (?, ?, ?, ?)", SQL_NTS);

    if (!SQL_SUCCEEDED(ret)) {
        printf("Erro ao abrir o chamado:\n");
        mostrar_erro(SQL_HANDLE_STMT, stmt);
    } else if (SQLFetch(stmt) == SQL_SUCCESS) {
        printf("\nChamado #%d aberto com sucesso.\n", ler_coluna_int(stmt, 1));
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
}

/* =========================================================
   Editar chamado (Cliente)
   O cliente corrige assunto, setor de envio e descrição de um
   chamado DELE enquanto nenhum técnico assumiu.
   ========================================================= */

void editar_chamado(void) {
    Chamado c;
    char    novo_titulo[TAM_TITULO], nova_descricao[TAM_DESCRICAO];

    if (!pedir_chamado("Editar chamado", &c)) return;

    if (c.id_status != STATUS_ABERTO || c.id_tecnico != 0) {
        printf("O chamado #%d já está em atendimento ou fechado e não pode ser editado.\n",
               c.id_chamado);
        return;
    }

    printf("\nComo está agora:");
    mostrar_chamado(&c);

    SQLINTEGER novo_destino = c.id_setor_destino;
    if (confirmar("Alterar o setor de envio? (S/N): ")) {
        novo_destino = escolher_setor("Qual setor de envio?");
        if (novo_destino == 0) return;
    }

    /* Assunto e descrição: Enter vazio mantém o que já está */
    printf("\nDigite o novo valor ou só Enter para manter.\n");
    ler_linha("Novo assunto: ", novo_titulo, TAM_TITULO);
    if (novo_titulo[0] == '\0') strcpy(novo_titulo, c.titulo);

    ler_linha("Nova descrição do problema:\n> ", nova_descricao, TAM_DESCRICAO);
    if (nova_descricao[0] == '\0') strcpy(nova_descricao, c.descricao);

    /* O WHERE confere de novo que o chamado é do cliente,
       continua Aberto e ninguém assumiu nesse meio-tempo */
    SQLINTEGER id_param    = c.id_chamado;
    SQLINTEGER solicitante = logado.id_usuario;
    SQLINTEGER aberto      = STATUS_ABERTO;
    SQLLEN ind_tit, ind_desc, linhas = 0;

    SQLHSTMT stmt = novo_comando();
    parametro_texto(stmt, 1, novo_titulo,    TAM_TITULO - 1,    &ind_tit);
    parametro_texto(stmt, 2, nova_descricao, TAM_DESCRICAO - 1, &ind_desc);
    parametro_int  (stmt, 3, &novo_destino);
    parametro_int  (stmt, 4, &id_param);
    parametro_int  (stmt, 5, &solicitante);
    parametro_int  (stmt, 6, &aberto);

    SQLRETURN ret = SQLExecDirect(stmt, (SQLCHAR *)
        "UPDATE Chamado "
        "SET titulo = ?, descricao = ?, id_setor_destino = ? "
        "WHERE id_chamado = ? AND id_solicitante = ? AND id_status = ? "
        "  AND id_tecnico IS NULL", SQL_NTS);

    if (!executou(ret)) {
        printf("Erro ao editar o chamado:\n");
        mostrar_erro(SQL_HANDLE_STMT, stmt);
    } else {
        SQLRowCount(stmt, &linhas);
        if (linhas > 0)
            printf("Chamado #%d atualizado.\n", c.id_chamado);
        else
            printf("O chamado mudou de situação e não pôde ser editado.\n");
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
}

/* =========================================================
   Atendimento (Técnico e Administrador)
   ========================================================= */

/* Técnico pega para si um chamado aberto que ainda não tem técnico */
void assumir_chamado(void) {
    Chamado c;

    if (!pedir_chamado("Assumir chamado", &c)) return;

    if (c.id_status == STATUS_FECHADO) {
        printf("O chamado #%d já está fechado.\n", c.id_chamado);
        return;
    }
    if (c.id_tecnico != 0) {
        printf("O chamado #%d já está com %s.\n", c.id_chamado, c.tecnico);
        return;
    }

    SQLINTEGER tecnico  = logado.id_usuario;
    SQLINTEGER id_param = c.id_chamado;
    SQLLEN     linhas   = 0;

    SQLHSTMT stmt = novo_comando();
    parametro_int(stmt, 1, &tecnico);
    parametro_int(stmt, 2, &id_param);

    /* "id_tecnico IS NULL" evita que dois técnicos assumam ao mesmo tempo */
    SQLRETURN ret = SQLExecDirect(stmt, (SQLCHAR *)
        "UPDATE Chamado SET id_tecnico = ? "
        "WHERE id_chamado = ? AND id_tecnico IS NULL", SQL_NTS);

    if (!executou(ret)) {
        printf("Erro ao assumir o chamado:\n");
        mostrar_erro(SQL_HANDLE_STMT, stmt);
    } else {
        SQLRowCount(stmt, &linhas);
        if (linhas > 0)
            printf("Você assumiu o chamado #%d.\n", c.id_chamado);
        else
            printf("Outro técnico assumiu o chamado antes de você.\n");
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
}

/* Fecha o chamado pedindo a descrição do que foi realizado (solucao).
   - Técnico: não fecha chamado que está com outro técnico.
   - Administrador: qualquer chamado.
   Quem fecha fica registrado como técnico, se ainda não houver um. */
void fechar_chamado(void) {
    Chamado c;
    char    solucao[TAM_DESCRICAO];

    if (!pedir_chamado("Fechar chamado", &c)) return;

    if (c.id_status == STATUS_FECHADO) {
        printf("O chamado #%d já está fechado.\n", c.id_chamado);
        return;
    }
    if (logado.id_perfil == PERFIL_TECNICO &&
        c.id_tecnico != 0 && c.id_tecnico != logado.id_usuario) {
        printf("O chamado #%d está com %s. Só ele ou um administrador pode fechar.\n",
               c.id_chamado, c.tecnico);
        return;
    }

    mostrar_chamado(&c);
    ler_texto("Descreva o que foi realizado:\n> ", solucao, TAM_DESCRICAO);

    SQLINTEGER tecnico  = logado.id_usuario;
    SQLINTEGER fechado  = STATUS_FECHADO;
    SQLINTEGER id_param = c.id_chamado;
    SQLLEN ind_solucao, linhas = 0;

    SQLHSTMT stmt = novo_comando();
    parametro_int  (stmt, 1, &fechado);
    parametro_texto(stmt, 2, solucao, TAM_DESCRICAO - 1, &ind_solucao);
    parametro_int  (stmt, 3, &tecnico);
    parametro_int  (stmt, 4, &id_param);
    parametro_int  (stmt, 5, &fechado);

    SQLRETURN ret = SQLExecDirect(stmt, (SQLCHAR *)
        "UPDATE Chamado "
        "SET id_status = ?, data_fechamento = SYSDATETIME(), "
        "    solucao = ?, "
        "    id_tecnico = COALESCE(id_tecnico, ?) "
        "WHERE id_chamado = ? AND id_status <> ?", SQL_NTS);

    if (!executou(ret)) {
        printf("Erro ao fechar o chamado:\n");
        mostrar_erro(SQL_HANDLE_STMT, stmt);
    } else {
        SQLRowCount(stmt, &linhas);
        if (linhas > 0)
            printf("Chamado #%d fechado.\n", c.id_chamado);
        else
            printf("Chamado não encontrado ou já está fechado.\n");
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
}

/* =========================================================
   Menus de cada perfil
   As listas de chamados mostram os chamados e, logo abaixo,
   as ações possíveis. Depois de cada ação a lista aparece de
   novo, já atualizada.
   ========================================================= */

/* Cliente: lista os chamados dele e oferece editar um deles */
void consultar_chamados_cliente(void) {
    int opcao;
    do {
        if (listar_chamados(LISTAR_MEUS) == 0)
            return;

        printf("\n1 - Editar um chamado\n");
        printf("0 - Voltar\n");
        printf("Opção: ");
        opcao = ler_opcao();

        if (opcao == 1)
            editar_chamado();
        else if (opcao != 0)
            printf("Opção inválida.\n");
    } while (opcao != 0);
}

/* Técnico: lista os chamados abertos e oferece assumir um deles */
void chamados_abertos_tecnico(void) {
    int opcao;
    do {
        if (listar_chamados(LISTAR_ABERTOS) == 0)
            return;

        printf("\n1 - Assumir um chamado\n");
        printf("0 - Voltar\n");
        printf("Opção: ");
        opcao = ler_opcao();

        if (opcao == 1)
            assumir_chamado();
        else if (opcao != 0)
            printf("Opção inválida.\n");
    } while (opcao != 0);
}

/* Técnico: lista os chamados que ele assumiu e oferece fechar um deles */
void meus_atendimentos(void) {
    int opcao;
    do {
        if (listar_chamados(LISTAR_ATENDIMENTOS) == 0)
            return;

        printf("\n1 - Fechar um chamado\n");
        printf("0 - Voltar\n");
        printf("Opção: ");
        opcao = ler_opcao();

        if (opcao == 1)
            fechar_chamado();
        else if (opcao != 0)
            printf("Opção inválida.\n");
    } while (opcao != 0);
}

/* Administrador: lista os chamados abertos e oferece fechar um deles */
void chamados_abertos_admin(void) {
    int opcao;
    do {
        if (listar_chamados(LISTAR_ABERTOS) == 0)
            return;

        printf("\n1 - Fechar um chamado\n");
        printf("0 - Voltar\n");
        printf("Opção: ");
        opcao = ler_opcao();

        if (opcao == 1)
            fechar_chamado();
        else if (opcao != 0)
            printf("Opção inválida.\n");
    } while (opcao != 0);
}

void menu_cliente(void) {
    int opcao;
    do {
        printf("\n===== CLIENTE - %s =====\n", logado.nome);
        printf("1 - Consultar chamados\n");
        printf("2 - Abrir chamado\n");
        printf("0 - Sair da conta\n");
        printf("Opção: ");
        opcao = ler_opcao();

        switch (opcao) {
            case 1:  consultar_chamados_cliente(); break;
            case 2:  abrir_chamado();              break;
            case 0:  break;
            default: printf("Opção inválida.\n");
        }
    } while (opcao != 0);
}

void menu_tecnico(void) {
    int opcao;
    do {
        printf("\n===== TÉCNICO - %s =====\n", logado.nome);
        printf("1 - Chamados abertos\n");
        printf("2 - Meus atendimentos\n");
        printf("3 - Chamados fechados\n");
        printf("4 - Abrir chamado\n");
        printf("0 - Sair da conta\n");
        printf("Opção: ");
        opcao = ler_opcao();

        switch (opcao) {
            case 1:  chamados_abertos_tecnico();       break;
            case 2:  meus_atendimentos();              break;
            case 3:  listar_chamados(LISTAR_FECHADOS); break;
            case 4:  abrir_chamado();                  break;
            case 0:  break;
            default: printf("Opção inválida.\n");
        }
    } while (opcao != 0);
}

void menu_admin(void) {
    int opcao;
    do {
        printf("\n===== ADMINISTRADOR - %s =====\n", logado.nome);
        printf("1 - Chamados abertos\n");
        printf("2 - Chamados fechados\n");
        printf("3 - Abrir chamado\n");
        printf("4 - Cadastrar usuário\n");
        printf("5 - Listar usuários\n");
        printf("0 - Sair da conta\n");
        printf("Opção: ");
        opcao = ler_opcao();

        switch (opcao) {
            case 1:  chamados_abertos_admin();         break;
            case 2:  listar_chamados(LISTAR_FECHADOS); break;
            case 3:  abrir_chamado();                  break;
            case 4:  cadastrar_usuario_admin();        break;
            case 5:  usuarios_admin();                 break;
            case 0:  break;
            default: printf("Opção inválida.\n");
        }
    } while (opcao != 0);
}

/* =========================================================
   Main
   ========================================================= */

int main(void) {
    /* Console no mesmo padrão de acentos do Windows/ODBC.
       Compile com -fexec-charset=CP1252 para os textos do
       programa também saírem nesse padrão. */
    SetConsoleCP(1252);
    SetConsoleOutputCP(1252);

    if (!conectar()) {
        printf("\nPressione Enter para sair...");
        getchar();
        return 1;
    }

    int opcao;
    do {
        printf("\n===== CONTROLE DE CHAMADOS =====\n");
        printf("1 - Entrar\n");
        printf("2 - Primeiro acesso\n");
        printf("0 - Sair\n");
        printf("Opção: ");
        opcao = ler_opcao();

        int entrou = 0;
        switch (opcao) {
            case 1:  entrou = entrar();          break;
            case 2:  entrou = primeiro_acesso(); break;
            case 0:  printf("Saindo...\n");      break;
            default: printf("Opção inválida.\n");
        }

        /* Se alguém entrou, abre o menu do perfil dessa pessoa */
        if (entrou) {
            if (logado.id_perfil == PERFIL_ADMIN)
                menu_admin();
            else if (logado.id_perfil == PERFIL_TECNICO)
                menu_tecnico();
            else
                menu_cliente();
            printf("Até logo, %s.\n", logado.nome);
        }
    } while (opcao != 0);

    desconectar();
    return 0;
}
