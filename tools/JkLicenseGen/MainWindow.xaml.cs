using System;
using System.Windows;
using System.Windows.Input;

namespace JkLicenseGen
{
    public partial class MainWindow : Window
    {
        public MainWindow()
        {
            InitializeComponent();
            DevBox.Focus();
            Hint.Text = "提示：在设备码框里按回车即可生成。";
        }

        private void Generate_Click(object sender, RoutedEventArgs e)
        {
            string input = DevBox.Text;
            if (string.IsNullOrWhiteSpace(input))
            {
                SetResult(string.Empty, "请先输入设备码。", false);
                return;
            }

            try
            {
                string lic = LicenseAlgorithm.Generate(input, out string norm);
                // 把用户可能乱敲的格式回写成标准形式，方便核对
                if (DevBox.Text != norm) DevBox.Text = norm;
                SetResult(lic, $"设备码 {norm} 的授权码已生成，可点「复制」后在设备上填写。", true);
            }
            catch (FormatException ex)
            {
                SetResult(string.Empty, ex.Message, false);
            }
        }

        private void Copy_Click(object sender, RoutedEventArgs e)
        {
            if (string.IsNullOrEmpty(LicBox.Text)) return;
            try
            {
                Clipboard.SetText(LicBox.Text);
                Hint.Text = "已复制到剪贴板：" + LicBox.Text;
            }
            catch (Exception ex)
            {
                Hint.Text = "复制失败：" + ex.Message;
            }
        }

        private void SelfTest_Click(object sender, RoutedEventArgs e)
        {
            bool ok = LicenseAlgorithm.SelfTest(out string detail);
            MessageBox.Show(detail + (ok ? "\n自检通过 ✓" : "\n自检未通过 ✗"),
                            "算法自检（两组实机真值）",
                            MessageBoxButton.OK,
                            ok ? MessageBoxImage.Information : MessageBoxImage.Error);
        }

        private void Clear_Click(object sender, RoutedEventArgs e)
        {
            DevBox.Clear();
            SetResult(string.Empty, "已清空。", false);
            DevBox.Focus();
        }

        private void DevBox_TextChanged(object sender, System.Windows.Controls.TextChangedEventArgs e)
        {
            // 输入一变，旧结果就失效，避免"看着上一个码去填"的误用
            if (!string.IsNullOrEmpty(LicBox.Text))
                SetResult(string.Empty, string.Empty, false);
        }

        private void SetResult(string lic, string hint, bool hasResult)
        {
            LicBox.Text = lic ?? string.Empty;
            CopyBtn.IsEnabled = hasResult;
            if (!string.IsNullOrEmpty(hint)) Hint.Text = hint;
        }
    }
}
