#include <jni.h>

#include <aurora/core.hpp>
#include <aurora/program.hpp>

#include "ctru_demo_3dsx.hpp"
#include "threads_demo_elf.hpp"

#include <cstdint>
#include <exception>
#include <iomanip>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr std::uint32_t kMoveSevenR0 = 0xE3A00007;
constexpr std::uint32_t kAddFiveToR0 = 0xE2800005;
constexpr std::uint32_t kExpectedR0 = 12;
constexpr std::uint32_t kExpectedProgramCounter = 8;
constexpr std::uint32_t kElfExpectedProgramCounter = 0x1008;
constexpr std::size_t kElfCodeOffset = 0x100;
constexpr std::size_t kThreadsDemoBudget = 100000;
constexpr std::size_t kCtruDemoBudget = 5000000;


std::string hex(std::uint32_t value) {
    std::ostringstream output;
    output << "0x" << std::uppercase << std::hex
           << std::setw(8) << std::setfill('0') << value;
    return output.str();
}

class Diagnostic final {
public:
    Diagnostic() : memory_(8) {
        reset();
    }

    bool reset() noexcept {
        cpu_.reset();
        return memory_.write32(0, kMoveSevenR0)
            && memory_.write32(4, kAddFiveToR0);
    }

    std::string run() {
        if (!reset()) {
            return "Falha ao preparar a memória do diagnóstico.";
        }

        const aurora::RunResult result = cpu_.run(memory_, 2);
        std::uint32_t register_zero = 0;
        if (!cpu_.get_register(0, register_zero)) {
            return "Falha ao ler o registrador R0.";
        }

        std::ostringstream message;
        message << "Instruções executadas: " << result.steps_executed << '\n'
                << "R0 = " << hex(register_zero) << '\n'
                << "PC = " << hex(cpu_.program_counter()) << '\n';

        switch (result.status) {
        case aurora::RunStatus::step_limit_reached:
            if (result.steps_executed == 2
                && register_zero == kExpectedR0
                && cpu_.program_counter() == kExpectedProgramCounter) {
                message << "Diagnóstico aprovado: 2 instruções, R0 = 12.";
            } else {
                message << "Divergência no diagnóstico: esperado 2 instruções, "
                        << "R0 = 12 e PC = 0x00000008.";
            }
            break;
        case aurora::RunStatus::unsupported_instruction:
            message << "Instrução sem suporte em " << hex(result.address)
                    << " (" << hex(result.instruction) << ").";
            break;
        case aurora::RunStatus::memory_fault:
            message << "Falha de memória em " << hex(result.address) << ".";
            break;
        case aurora::RunStatus::supervisor_call:
        case aurora::RunStatus::process_exited:
        case aurora::RunStatus::guest_break:
        case aurora::RunStatus::deadlock:
        case aurora::RunStatus::unsupported_supervisor_call:
        case aurora::RunStatus::kernel_failure:
            message << "Parada inesperada em " << hex(result.address) << ".";
            break;
        }
        return message.str();
    }

private:
    aurora::Memory memory_;
    aurora::Cpu cpu_;
};

Diagnostic& diagnostic() {
    static Diagnostic instance;
    return instance;
}

jstring to_java_string(JNIEnv* environment, const std::string& value) {
    return environment->NewStringUTF(value.c_str());
}

void write_u16(std::vector<std::uint8_t>& bytes, std::size_t offset,
               std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void write_u32(std::vector<std::uint8_t>& bytes, std::size_t offset,
               std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

std::vector<std::uint8_t> make_elf_fixture() {
    std::vector<std::uint8_t> bytes(kElfCodeOffset + 8, 0);
    bytes[0] = 0x7F;
    bytes[1] = 'E';
    bytes[2] = 'L';
    bytes[3] = 'F';
    bytes[4] = 1;  // ELF32
    bytes[5] = 1;  // Little-endian
    bytes[6] = 1;  // ELF version 1
    write_u16(bytes, 16, 2);  // ET_EXEC
    write_u16(bytes, 18, 40);  // EM_ARM
    write_u32(bytes, 20, 1);
    write_u32(bytes, 24, 0x1000);  // Entry point
    write_u32(bytes, 28, 52);  // Program-header table offset
    write_u16(bytes, 40, 52);  // ELF header size
    write_u16(bytes, 42, 32);  // Program-header size
    write_u16(bytes, 44, 1);  // One PT_LOAD

    write_u32(bytes, 52, 1);  // PT_LOAD
    write_u32(bytes, 56, static_cast<std::uint32_t>(kElfCodeOffset));
    write_u32(bytes, 60, 0x1000);  // Virtual address
    write_u32(bytes, 64, 0x1000);  // Physical address
    write_u32(bytes, 68, 8);  // File size
    write_u32(bytes, 72, 12);  // Memory size, including zero-filled bytes
    write_u32(bytes, 76, 5);  // Read + execute
    write_u32(bytes, 80, 4);  // Alignment

    // ARM: MOV R0, #7; ADD R0, R0, #5.
    write_u32(bytes, kElfCodeOffset, 0xE3A00007);
    write_u32(bytes, kElfCodeOffset + 4, 0xE2800005);
    return bytes;
}

std::string run_elf_diagnostic() {
    aurora::Session session;
    const aurora::ProgramLoadResult loaded = session.load(make_elf_fixture());
    if (!loaded) {
        return "Falha ao carregar o ELF de teste: " + loaded.diagnostic;
    }
    if (loaded.entry_point != 0x1000 || session.state() != aurora::SessionState::ready) {
        return "O ELF foi carregado, mas a sessão não ficou pronta no endereço esperado.";
    }
    if (!session.start() || session.state() != aurora::SessionState::running) {
        return "O ELF foi carregado, mas não foi possível iniciar a sessão.";
    }

    const std::optional<aurora::RunResult> result = session.run_for(2);
    std::uint32_t register_zero = 0;
    if (!result) {
        return "A sessão não retornou resultado após o orçamento de 2 instruções.";
    }
    if (result->status != aurora::RunStatus::step_limit_reached ||
        result->steps_executed != 2 ||
        !session.get_register(0, register_zero) ||
        register_zero != kExpectedR0 ||
        session.program_counter() != kElfExpectedProgramCounter) {
        return "Divergência no ELF: esperado limite de 2 instruções, R0 = 12 e PC = 0x00001008.";
    }

    if (!session.pause() || session.state() != aurora::SessionState::paused ||
        session.run_for(1).has_value()) {
        return "A pausa da sessão ELF não foi respeitada.";
    }
    if (!session.resume() || session.state() != aurora::SessionState::running) {
        return "Não foi possível retomar a sessão ELF pausada.";
    }
    if (!session.stop() || session.state() != aurora::SessionState::stopped) {
        return "Não foi possível encerrar a sessão ELF.";
    }

    std::ostringstream message;
    message << "ELF32 ARM carregado e iniciado.\n"
            << "Resultado: limite de 2 instruções alcançado.\n"
            << "R0 = " << hex(register_zero) << '\n'
            << "PC = " << hex(kElfExpectedProgramCounter) << '\n'
            << "Pausa, retomada e encerramento aprovados.";
    return message.str();
}

std::string describe_stop(const aurora::RunResult& result) {
    switch (result.status) {
    case aurora::RunStatus::process_exited:
        return "o programa encerrou normalmente";
    case aurora::RunStatus::step_limit_reached:
        return "limite de instruções alcançado";
    case aurora::RunStatus::unsupported_instruction:
        return "instrução sem suporte " + hex(result.instruction) +
               " em " + hex(result.address);
    case aurora::RunStatus::memory_fault:
        return "falha de memória na instrução em " + hex(result.address);
    case aurora::RunStatus::guest_break:
        return "o programa detectou um erro e chamou Break em " + hex(result.address);
    case aurora::RunStatus::deadlock:
        return "todas as threads ficaram bloqueadas";
    case aurora::RunStatus::supervisor_call:
    case aurora::RunStatus::unsupported_supervisor_call:
        return "SVC sem suporte " + hex(result.instruction & 0x00FFFFFFU) +
               " em " + hex(result.address);
    case aurora::RunStatus::kernel_failure:
        return "limite interno do kernel em " + hex(result.address);
    }
    return "motivo desconhecido";
}

std::string run_program(const std::vector<std::uint8_t>& program, std::size_t budget) {
    aurora::Session session;
    const aurora::ProgramLoadResult loaded = session.load(program);
    if (!loaded) {
        return "Falha ao carregar o programa em C: " + loaded.diagnostic;
    }
    if (!session.start()) {
        return "Não foi possível iniciar o programa em C.";
    }
    const std::optional<aurora::RunResult> result = session.run_for(budget);
    if (!result) {
        return "O programa em C não retornou resultado.";
    }

    std::ostringstream message;
    message << session.debug_output()
            << "Instruções executadas: " << result->steps_executed << '\n'
            << "Parada: " << describe_stop(*result) << '.';
    return message.str();
}

jstring run_program_for_java(JNIEnv* environment, const std::uint8_t* begin,
                             const std::uint8_t* end, std::size_t budget) {
    try {
        return to_java_string(environment, run_program({begin, end}, budget));
    } catch (const std::exception& error) {
        return to_java_string(
            environment,
            std::string("Exceção ao executar o programa em C: ") + error.what());
    } catch (...) {
        return to_java_string(
            environment, "Falha inesperada ao executar o programa em C.");
    }
}

}  // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_com_aurora3ds_diagnostic_MainActivity_nativeResetDiagnostic(
    JNIEnv* environment,
    jobject) {
    if (!diagnostic().reset()) {
        return to_java_string(
            environment, "Falha ao reiniciar a memória do diagnóstico.");
    }
    return to_java_string(environment, "Diagnóstico pronto para executar.");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_aurora3ds_diagnostic_MainActivity_nativeRunDiagnostic(
    JNIEnv* environment,
    jobject) {
    return to_java_string(environment, diagnostic().run());
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_aurora3ds_diagnostic_MainActivity_nativeRunElfDiagnostic(
    JNIEnv* environment,
    jobject) {
    try {
        return to_java_string(environment, run_elf_diagnostic());
    } catch (const std::exception& error) {
        return to_java_string(
            environment,
            std::string("Exceção ao executar o ELF de teste: ") + error.what());
    } catch (...) {
        return to_java_string(
            environment, "Falha inesperada ao executar o ELF de teste.");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_aurora3ds_diagnostic_MainActivity_nativeRunThreadsDemo(
    JNIEnv* environment,
    jobject) {
    return run_program_for_java(environment,
                                std::begin(aurora::fixtures::threads_demo_elf),
                                std::end(aurora::fixtures::threads_demo_elf),
                                kThreadsDemoBudget);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_aurora3ds_diagnostic_MainActivity_nativeRunCtruDemo(
    JNIEnv* environment,
    jobject) {
    return run_program_for_java(environment,
                                std::begin(aurora::fixtures::ctru_demo_3dsx),
                                std::end(aurora::fixtures::ctru_demo_3dsx),
                                kCtruDemoBudget);
}

extern "C" JNIEXPORT jint JNICALL
Java_com_aurora3ds_diagnostic_MainActivity_nativeSetButton(
    JNIEnv*, jobject, jint button_index, jboolean pressed) {
    if (button_index < 0 || button_index >= 12) return -1;
    // Activity input callbacks run on the UI thread, which owns this session.
    static aurora::Session session;
    static aurora::HidInput input;
    static std::uint64_t tick = 0;
    try {
        if (session.state() != aurora::SessionState::running) {
            auto elf = make_elf_fixture();
            elf.resize(kElfCodeOffset + 16);
            write_u32(elf, 68, 16);
            write_u32(elf, 72, 16);
            write_u32(elf, kElfCodeOffset, 0xE59F1004);      // LDR r1, [pc, #4]
            write_u32(elf, kElfCodeOffset + 4, 0xE5910000);  // LDR r0, [r1]
            write_u32(elf, kElfCodeOffset + 8, 0xEAFFFFFC);  // B to entry
            write_u32(elf, kElfCodeOffset + 12,
                      aurora::Session::hid_shared_memory_base + 0x1C);
            if (!session.load(elf) || !session.start()) return -1;
            input = {};
            tick = 0;
        }
        const auto bit = std::uint32_t{1} << button_index;
        if (pressed) {
            input.buttons |= bit;
        } else {
            input.buttons &= ~bit;
        }
        if (!session.update_hid(input, tick++)) return -1;
        const auto result = session.run_for(3);
        std::uint32_t buttons = 0;
        if (!result || result->status != aurora::RunStatus::step_limit_reached ||
            !session.get_register(0, buttons)) return -1;
        return static_cast<jint>(buttons);
    } catch (...) {
        return -1;
    }
}
