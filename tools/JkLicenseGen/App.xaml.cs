using System;
using System.Windows;
using System.Windows.Input;

namespace JkLicenseGen
{
    public partial class App : Application
    {
        protected override void OnStartup(StartupEventArgs e)
        {
            base.OnStartup(e);
            // 开机先跑一次自检：常量被改坏 / 算法写错时立刻暴露，而不是等用户对不上码才发现
            bool ok = LicenseAlgorithm.SelfTest(out string detail);
            if (!ok)
            {
                MessageBox.Show("算法自检未通过，生成的授权码不可用：\n\n" + detail,
                                "JkLicenseGen", MessageBoxButton.OK, MessageBoxImage.Error);
            }
        }
    }
}
